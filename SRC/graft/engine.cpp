// Copyright (C) 2025-2026 6wingSerap
// SPDX-License-Identifier: GPL-3.0-or-later
#include "graft/engine.hpp"
#include "graft/battleye.hpp"
#include "graft/defines.hpp"
#include "graft/frame.hpp"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "graft/loader.hpp"
#include "graft/native.hpp"
#include "graft/plugins.hpp"
#include "graft/scan.hpp"
#include "graft/script.hpp"
#include "graft/stages.hpp"
#include "graft/world_events.hpp"

namespace graft {
namespace {

// Маяк порядка: движок регистрирует ядро одним проходом; ловим момент по имени
// ванильного натива и до-регистрируем свои в том же script-контексте (модуль 1_Core).
constexpr const char* kAnchor = "MemoryValidation";

scan::api g_api{};
scan::reg_global_fn g_orig = nullptr;

bool g_busy = false;
// Поиск функции класса по имени: у него нет своей строки-маяка, но он — первый вызов
// внутри линковщика, а тот — первый вызов внутри RegisterMethod (re/.../sub_140352DB0.c).
// Не нашёлся — работаем без него: script::bind понимает нуль как «поиска нет».
std::expected<std::uintptr_t, miss> g_find_index = std::unexpected(miss::not_found);

// Сколько байт от начала функции смотреть в поисках её первого `call`. И у RegisterMethod, и
// у линковщика он стоит сразу за прологом и сборкой аргументов; число эмпирическое — по
// декомпиляции 1.29 — и взято с запасом на пролог. Дальше пошли бы уже другие вызовы, и
// «первый» перестал бы быть тем самым.
constexpr std::size_t kFirstCallWindow = 0x60;

std::wstring exe_path() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::wstring(buf, n);
}

// Каталог игры: тот, где лежит exe, а с ним и hid.dll.
std::wstring game_dir() {
    const std::wstring path = exe_path();
    const std::size_t  slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : path.substr(0, slash);
}

// Номер приложения Steam — так же, как его берёт движок: Steam сообщает его процессу в
// SteamAppId, без Steam он лежит в steam_appid.txt рядом с exe. Нет нигде — ноль, и
// profile_folder отдаст розничную папку, как и движок.
std::uint32_t steam_app_id(const std::wstring& dir) {
    wchar_t buf[16];
    if (const DWORD n = GetEnvironmentVariableW(L"SteamAppId", buf, 16); n > 0 && n < 16) {
        return static_cast<std::uint32_t>(std::wcstoul(buf, nullptr, 10));
    }
    std::uint32_t id = 0;
    std::ifstream(std::filesystem::path{dir} / L"steam_appid.txt") >> id;
    return id;
}

// Профиль, куда игра кладёт script- и crash-логи, — и наш журнал к ним. `-profiles=`
// относительный считается от каталога exe: движок переходит туда до разбора ключей
// (DayZServer 1.29 sub_1403E3140). Ключа нет — у сервера и клиента одинаково
// %LOCALAPPDATA%\<папка приложения> (sub_1408CDE20). Пусто — нет и переменной.
// shortcut: движок остаётся в рабочем каталоге, если в нём самом есть dta (запуск из
// чужой установки игры); не учтено, как и в loader::candidates для -mod=.
std::string profile_of(const std::wstring& dir) {
    const std::string given = plugins::profile_dir(loader::narrow(GetCommandLineW()));
    if (!given.empty()) {
        const std::filesystem::path path{std::u8string{given.begin(), given.end()}};
        return loader::narrow((std::filesystem::path{dir} / path).wstring());
    }
    wchar_t     buf[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        return {};
    }
    const std::string_view folder = plugins::profile_folder(steam_app_id(dir));
    return loader::narrow(std::wstring(buf, n) + L"\\" + std::wstring(folder.begin(), folder.end()));
}
} // namespace

// Роль — по тому, как игру запустили. Ни на что внутри движка это не опирается и потому
// работает ещё до того, как он проснулся. Клиенту хост нужен тоже: скан на розничном
// клиенте 1.29 находит все точки и по форме совпадает с серверным
// (RESEARCH/theory/client.md); не нужен он только под BattlEye (см. battleye.hpp).
role process_role() {
    static const role cached = role_of(exe_path(), GetCommandLineW());
    return cached;
}

namespace {

// Общая часть: зарегистрировать метод на уже найденном классе и привести флаги к
// member-виду (движок, создавая функцию раньше разбора мода, метит её static|external).
void register_on_class(void* ctx, void* cls, std::string_view owner, const char* class_name, const char* name, void* impl, bool is_static, bool marshalled) {
    void* desc = g_api.register_method(ctx, cls, name, impl, 0, 1);
    std::uint32_t before = 0;
    std::uint32_t after = 0;
    if (desc) {
        auto* flags =
            reinterpret_cast<std::uint32_t*>(static_cast<char*>(desc) + layout::desc_flags);
        before = *flags;
        if (is_static) {
            *flags |= layout::flag_static;
        } else {
            *flags &= ~(layout::flag_static | layout::flag_external);
        }
        // 0x20 — native, 0x40 — маршалируемый. Компилятор ставит их по модификатору
        // `native`; у методов шаблонного класса дескриптор пустой, поэтому ставим сами.
        if (marshalled) {
            *flags = (*flags | layout::flag_marshalled) & ~layout::flag_native;
        }
        after = *flags;
    }
    log(std::format("+ [{}] {}.{} ({}, flags {:#x} -> {:#x})", owner, class_name, name, is_static ? "static" : "member", before, after));
}

// Классы, которых в момент врезки ещё нет. Таких два вида: игровые (Object объявлен в
// 3_Game) и ИНСТАНЦИАЦИИ шаблонных классов мода — `CppHashMap<string,int>` это отдельный
// скриптовый класс, и появляется он вместе с модулем, где шаблон впервые использован.
// Держим их в очереди и пробуем снова на регистрации каждого следующего модуля.
std::vector<plugins::entry> g_pending;
bool g_retrying = false;

// Хост стоит в том же реестре под этим именем (loader.cpp).
constexpr std::string_view kHostOwner = "graft";

void register_all(void* ctx) {
    // Служебные нативы самого хоста — одни и те же шестнадцать строк в каждом журнале,
    // поэтому одной строкой в конце. Нативы плагинов перечисляются поимённо: по ним
    // видно, дошла ли до движка регистрация именно твоего натива.
    std::size_t host_globals = 0;
    for (const plugins::entry& e : loader::registry()) {
        const graft_native_desc& n = *e.desc;
        const std::string_view   owner = e.owner ? e.owner : "?";
        if (!n.class_name) {
            // через трамплин, иначе рекурсия в собственный хук
            g_orig(ctx, n.name, n.impl, 0);
            if (owner == kHostOwner) {
                ++host_globals;
            } else {
                log(std::format("+ [{}] global {}", owner, n.name));
            }
            continue;
        }
        void* cls = g_api.find_class(ctx, n.class_name);
        if (!cls) {
            g_pending.push_back(e);
            log(std::format("~ deferred: [{}] {}.{} (class not there yet)", owner, n.class_name, n.name));
            continue;
        }
        // Регистрация возвращает дескриптор функции. Если объявления в скрипте ещё нет
        // (мод разбирается позже ядра), движок создаёт функцию сам — и помечает её
        // static/external. Позже компилятор наткнётся на member-объявление и скажет
        // «linked as static/external but declared as member». Поэтому сразу приводим
        // флаги к тому виду, в каком их ждёт объявление: у ванильных member-нативов
        // бита 0x4 нет (string.Length = 0x4a28, map.Count = 0xc08).
        register_on_class(ctx, cls, owner, n.class_name, n.name, n.impl, n.is_static != 0,
                          n.marshalled != 0);
    }
    if (host_globals) {
        log(std::format("+ [{}] globals: {} (the host's own Graft* and IsGrafted)", kHostOwner, host_globals));
    }
}

// Контексты модулей копим на регистрации методов: в основном контексте игровых классов
// (Object, EntityAI) ещё нет, они появляются в поздних модулях.
scan::reg_method_fn g_orig_method = nullptr;

// Ещё раз пройтись по отложенным: к моменту регистрации следующего модуля недостающие
// классы уже разобраны. Дёшево — очередь короткая и пустеет.
void retry_pending() {
    if (g_pending.empty() || g_retrying) {
        return;
    }
    g_retrying = true;
    std::vector<plugins::entry> still;
    for (const plugins::entry& e : g_pending) {
        const graft_native_desc& n = *e.desc;
        if (!script::register_method_late(n.class_name, n.name, n.impl, n.is_static != 0,
                                          n.marshalled != 0)) {
            still.push_back(e);
            continue;
        }
        log(std::format("+ [{}] {}.{} (deferred)", e.owner ? e.owner : "?", n.class_name, n.name));
    }
    g_pending.swap(still);
    g_retrying = false;
}

// Врезка сообщает ФАКТ и больше ничего: кто на него подписан — дело подписчиков
// (см. install). Ни шапки, ни отложенных нативов здесь знать не надо.
void* __fastcall hook_register_method(void* ctx, void* cls, const char* name, void* impl,
                                      unsigned ret_buf, char create) {
    script::note_context(ctx);
    void* result = g_orig_method(ctx, cls, name, impl, ret_buf, create);
    stage::note_registration(ctx, script::class_name(cls));
    stage::pump();
    return result;
}

void* __fastcall hook_register_global(void* ctx, const char* name, void* impl,
                                      unsigned ret_buf) {
    void* result = g_orig(ctx, name, impl, ret_buf);
    // Заодно запоминаем чужую глобаль: другого способа узнать импл движковой функции без
    // класса нет, а через них ходят журналы игры (Print, ErrorEx) — см. script::find_global.
    script::note_global(name, impl);
    // Проход регистрации ядра — наш момент: скрипты модуля уже разобраны (FindClass
    // видит и классы мода), но ещё не слинкованы. На 1.29 проход ровно один; если
    // движок когда-то начнёт гонять его на каждый ctx — подсядем в каждый.
    if (!g_busy && name && std::strcmp(name, kAnchor) == 0) {
        g_busy = true;  // свои же вызовы идут через этот хук — не зациклиться
        loader::mark("anchor caught, registering");
        // Сначала оживляем доступ к методам классов: он нужен уже самой регистрации,
        // чтобы понять, есть ли для натива объявление в скрипте.
        script::set_register_method(reinterpret_cast<void*>(g_api.register_method));
        script::bind(ctx, reinterpret_cast<void*>(g_api.find_class), reinterpret_cast<void*>(g_find_index.value_or(0)));
        register_all(ctx);
        // Дальше движок начнёт разбирать модули; лестница поймает это сама.
        stage::pump();
        g_busy = false;
    }
    return result;
}

// Проверка линковки модуля: скрипты разобраны, движок сверяет native-методы с импл. Что
// это за окно и кому оно нужно — в stages.hpp (on_link). Имени у функции нет, есть строка
// предупреждения — одна на образ.
constexpr const char* kLinkCheck = "Method not linked '%s.%s'";
using link_check_fn              = std::uint64_t(__fastcall*)(void* compiler, void* errors);
link_check_fn g_orig_link_check  = nullptr;

std::uint64_t __fastcall hook_link_check(void* compiler, void* errors) {
    stage::note_link();
    return g_orig_link_check(compiler, errors);
}

}  // namespace

void install() {
    const std::wstring dir  = game_dir();
    const role         self = process_role();
    // Журналы кладём туда же, куда игра кладёт свои script- и crash-логи: в профиль
    // (profile_of). Пути везде UTF-8: у клиента имя пользователя бывает любым, и обрезка
    // до ASCII оставила бы его без журнала.
    const std::string profile = profile_of(dir);
    set_log_dir(profile.empty() ? loader::narrow(dir) : profile);
    say_banner();
    // Баннер несёт версию рисунком; для отчёта об ошибке нужна строка, где есть и числа
    // контракта: плагин другого ABI хост не загрузит.
    log(std::format("versions: host {}, ABI {}, LAYOUT {}", GRAFT_VERSION, GRAFT_ABI_VERSION, GRAFT_LAYOUT_VERSION));
    log(std::format("process role: {}", self == role::server ? "server" : "client"));

    // Клиент: ПЕРВЫМ делом — наблюдение за BattlEye, до скана, врезок и плагинов. Под BE
    // хост не работает; не сумев встать на наблюдение, клиентом не продолжаем: BE мог бы
    // прийти позже, а мы об этом не узнали бы (см. battleye.hpp).
    if (self == role::client && !battleye::watch(&battleye::kill)) {
        log("! BattlEye watch failed to install - not starting the client without it");
        return;
    }

    const std::vector<scan::view>& sections = scan::image();
    const auto                     api      = scan::discover(sections);
    if (!api) {
        return;  // в процессе нет движка Enforce — просто уходим
    }
    g_api             = *api;
    const auto linker = scan::first_call(
        sections, reinterpret_cast<std::uintptr_t>(g_api.register_method), kFirstCallWindow);
    if (linker) {
        g_find_index = scan::first_call(sections, *linker, kFirstCallWindow);
    }

    // Через тот же сервис, что отдаётся плагинам: механика врезки в процессе одна, и хост
    // не исключение — иначе «одна копия» держалась бы на честном слове.
    hook(g_api.register_method, &hook_register_method, &g_orig_method);

    if (!hook(g_api.register_global, &hook_register_global, &g_orig)) {
        log("! RegisterGlobal hook failed - the host is not working");
        return;
    }

    // Привязка к кадру: хук на движковую точку входа скриптового OnUpdate.
    frame::install(sections);

    const auto link_check = scan::function_referencing(sections, kLinkCheck);
    if (!link_check ||
        !hook(reinterpret_cast<link_check_fn>(*link_check), &hook_link_check, &g_orig_link_check)) {
        log(std::format("! link check not found ({}): mod class methods will bind after it, "
                        "the script log will show 'Method not linked' (they will work)",
                        link_check ? "hook failed" : to_string(link_check.error())));
    }

    // Дефайн на каждый загруженный плагин: врезка ДО загрузчика (плагины грузятся ниже),
    // а сработает она позже — когда движок дойдёт до CfgMods. См. SRC/graft/defines.cpp.
    defines::install(sections);

    const auto rva = [&](const void* p) {
        return reinterpret_cast<std::uintptr_t>(p) -
               reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    };
    log(std::format("engine points found: RegisterGlobal={:#x} RegisterMethod={:#x} "
                    "FindClass={:#x} FindFunction={:#x}",
                    rva(reinterpret_cast<void*>(g_api.register_global)),
                    rva(reinterpret_cast<void*>(g_api.register_method)),
                    rva(reinterpret_cast<void*>(g_api.find_class)),
                    g_find_index ? rva(reinterpret_cast<void*>(*g_find_index)) : 0));
    loader::mark("hooks installed");

    // Кто чего ждёт — записано здесь, одним списком, а не размазано по врезкам.
    //
    // Отложенные нативы ждут КЛАССА: игровые классы и классы мода появляются не в первом
    // слое. Окно — проверка линковки модуля: модуль разобран, импл ещё можно положить.
    // Конец слоя — запасной путь, если проверку не нашли.
    stage::on_link([] { retry_pending(); });
    stage::on_layer_end([](const stage::layer&) { retry_pending(); });
    // Шапка ждёт, когда движку станет чем печатать: кадр вызова Print собирается по
    // шаблонам скриптовых переменных, а их приносит линковка модуля.
    stage::on(stage::step::linked, [] { say_banner_to_game(); });
    // Базовые события мира (игроки, миссия): источники спят, пока на них никто не подписан.
    world_events::install(events::host(), world_events::engine_probe());

    // ТОЛЬКО ТЕПЕРЬ грузим плагины: LoadLibrary — это десятки миллисекунд на каждый. Главный
    // поток ждёт на точке входа exe (graft/entry_hold.hpp), но не всегда и не дольше 30 с — без
    // стоянки маяк движка может прийти в любой момент. Хуки уже стоят, поэтому опоздать
    // некуда: обработчик маяка просто увидит готовый реестр.
    // Итог загрузки печатает сам загрузчик (таблица плагинов), а этап «встала врезка,
    // плагины загружены» — лестница; третья строка о том же ничего бы не добавила.
    loader::load(dir);
    stage::detail::reach(stage::step::armed);
}

void bind_pending() {
    retry_pending();
    // Одна жалоба на класс, а не на метод: методов у одного класса бывает два десятка.
    std::vector<std::pair<std::string_view, std::vector<std::string_view>>> by_class;
    for (const plugins::entry& e : g_pending) {
        const std::string_view cls = e.desc->class_name;
        auto                   it  = std::ranges::find(by_class, cls, &decltype(by_class)::value_type::first);
        if (it == by_class.end()) {
            by_class.emplace_back(cls, std::vector<std::string_view>{});
            it = std::prev(by_class.end());
        }
        it->second.push_back(e.desc->name);
    }
    for (const auto& [cls, methods] : by_class) {
        log(plugins::describe_unbound(cls, methods));
    }
}

}  // namespace graft
