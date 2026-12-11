// Copyright (C) 2025-2026 6wingSerap
// SPDX-License-Identifier: GPL-3.0-or-later WITH LicenseRef-GRAFT-plugin-exception-1.0
// Этот файл линкуется в КАЖДЫЙ плагин, поэтому едет с исключением: мод на GRAFT ничего
// не обязан — даже закрытый и платный. См. LICENSE-EXCEPTION.
// Клиентская половина библиотеки: то, что компилируется В КАЖДЫЙ ПЛАГИН.
//
// Здесь ровно две вещи — переходники к сервисам хоста и экспорт, которым плагин
// представляется. Всё остальное (трамплины, разбор аргументов, арена строк, чтения
// движковых структур) живёт в заголовках и компилируется прямо в плагин, поэтому
// горячий путь эту границу не пересекает вовсе.
//
// Правило, которое здесь нельзя нарушать: каждая функция ниже зовётся либо на старте,
// либо один раз на пару <класс, метод> (вызывающая сторона мемоизирует), либо на пути
// ошибки. Появится здесь что-то с горячего пути — плагин потеряет в скорости ровно на
// переход через таблицу импорта, и вентиль Perf_HotPathBudget это увидит.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "graft/abi.h"
#include "graft/engine.hpp"
#include "graft/events.hpp"
#include "graft/native.hpp"
#include "graft/script.hpp"

// Задаётся макросом GRAFT_PLUGIN в исходниках плагина. Если его забыли — линковщик
// скажет про неразрешённый graft_plugin_name_, и это лучше молчаливого «безымянный».
extern "C" const char* const graft_plugin_name_;
extern "C" const unsigned graft_plugin_version_;

namespace {

const graft_host_api* g_host = nullptr;

graft::script::method from_abi(const graft_method_info& info) {
    graft::script::method out;
    out.impl = info.impl;
    out.desc = info.desc;
    out.flags = info.flags;
    out.executable = info.executable != 0;
    return out;
}

}  // namespace

namespace graft {

void set_log_dir(std::string_view) {
    // Каталог журналов один на процесс и принадлежит хосту: плагину нечего им
    // распоряжаться — он и профиль сервера не знает.
}

void log(std::string_view line) {
    if (g_host) {
        // Сервис хоста — C-функция, ей нужен нольтерминированный указатель. Вьюха его
        // не гарантирует, поэтому здесь строка всё же строится — но только здесь и
        // только на пути журнала, который холодный.
        g_host->log(std::string{line}.c_str());
    }
}

// Имя подставляется само — то самое, которым плагин представился в GRAFT_PLUGIN.
// Дальше обе строки идут общим путём (log_script.cpp) — в журналы самой игры.
// Врезка — сервис хоста: механика в процессе одна, и она не наша. Своей плагину и не
// нужно: см. graft::hook в engine.hpp, там записано, чем кончаются две. Тем более что
// отказ от повторной врезки держит список целей хоста, а не библиотека под ним.
bool hook(void* target, void* detour, void** original) {
    return g_host && g_host->install_hook && g_host->install_hook(target, detour, original) != 0;
}

bool unhook(void* target) {
    return g_host && g_host->remove_hook && g_host->remove_hook(target) != 0;
}

bool hook_all(std::span<const hook_request> all) {
    if (all.empty()) {
        return true;
    }
    return g_host && g_host->install_hooks &&
           g_host->install_hooks(all.data(), static_cast<uint32_t>(all.size())) != 0;
}

bool print(std::string_view line) {
    return detail::say(false, graft_plugin_name_ ? graft_plugin_name_ : "plugin", line);
}

bool error(std::string_view line) {
    return detail::say(true, graft_plugin_name_ ? graft_plugin_name_ : "plugin", line);
}

}  // namespace graft

// ── События (graft/events.hpp): поля хоста «С 0.6» ───────────────────────────
// Хост старше 0.6 этих полей не имеет — size короче. Тогда событий нет: замыкание
// отпускаем сами (контракт: неудача — drop уже позван), а хосту одной строкой говорим почему.
//
// Объявления плагина (graft::on<E> вне функций, таймеры и задания из статиков) строятся раньше,
// чем хост представится: их заявки ждут здесь и уходят хосту из graft_plugin_entry.
namespace graft::detail {
namespace {

void say_no_events() {
    static std::atomic<bool> said{false};
    if (g_host && !said.exchange(true)) {
        g_host->log((std::string{"! "} + (graft_plugin_name_ ? graft_plugin_name_ : "plugin") +
                     ": хост старше graft 0.6 — событий, post и таймеров нет; обновите graft")
                        .c_str());
    }
}

std::vector<std::move_only_function<void()>>& pending_events() {
    static std::vector<std::move_only_function<void()>> all;
    return all;
}

bool settle(slot& s, std::uint64_t id) {
    if (id != 0) {
        s.id.store(id, std::memory_order_release);
    } else {
        s.alive.store(false, std::memory_order_release);
    }
    return id != 0;
}

// Хоста нет — заявка ждёт; есть, но без событий — отказ. true — заявку взяли в ожидание.
template <class F>
bool wait_for_host(F again) {
    if (g_host) {
        return false;
    }
    pending_events().emplace_back(std::move(again));
    return true;
}

} // namespace

bool events_ready() {
    // До watch включительно: frames дописан позже и без него события работают.
    return g_host && g_host->size >= offsetof(graft_host_api, frames) && g_host->post && g_host->subscribe && g_host->topic &&
           g_host->publish_topic && g_host->watch && g_host->add_timer && g_host->unsubscribe && g_host->on_script_thread;
}

std::uint64_t frames() {
    return g_host && g_host->size >= sizeof(graft_host_api) && g_host->frames ? g_host->frames() : 0;
}

bool host_bound() {
    return g_host != nullptr;
}

bool on_script_thread() {
    return events_ready() && g_host->on_script_thread() == 1;
}

bool script_thread_known() {
    return events_ready() && g_host->on_script_thread() != 0;
}

std::uint64_t epoch() {
    return events_ready() ? reinterpret_cast<std::uintptr_t>(g_host) : 0;
}

const graft_topic* topic(const char* name, std::uint32_t size, const char* where) {
    return events_ready() ? g_host->topic(name, size, where) : nullptr;
}

bool post(void (*run)(void*), void (*drop)(void*), void* ctx, const char* where) {
    if (wait_for_host([run, drop, ctx, w = std::string{where}] { post(run, drop, ctx, w.c_str()); })) {
        return true;
    }
    if (!events_ready()) {
        say_no_events();
        drop(ctx);
        return false;
    }
    return g_host->post(run, drop, ctx, where) != 0;
}

bool subscribe(const char* topic, std::uint32_t size, void (*handler)(void*, const void*), void (*drop)(void*), void* ctx, const char* where, const std::shared_ptr<slot>& s) {
    if (wait_for_host([=, w = std::string{where}] { subscribe(topic, size, handler, drop, ctx, w.c_str(), s); })) {
        return true;
    }
    if (!events_ready() || !s->alive.load(std::memory_order_acquire)) { // снят, ещё не дойдя до хоста
        if (!events_ready()) {
            say_no_events();
        }
        drop(ctx);
        return settle(*s, 0);
    }
    return settle(*s, g_host->subscribe(topic, size, handler, drop, ctx, where));
}

bool watch(const char* topic, std::uint32_t size, void (*changed)(void*, std::uint8_t), void (*drop)(void*), void* ctx, const char* where, const std::shared_ptr<slot>& s) {
    if (wait_for_host([=, w = std::string{where}] { watch(topic, size, changed, drop, ctx, w.c_str(), s); })) {
        return true;
    }
    if (!events_ready() || !s->alive.load(std::memory_order_acquire)) {
        if (!events_ready()) {
            say_no_events();
        }
        drop(ctx);
        return settle(*s, 0);
    }
    return settle(*s, g_host->watch(topic, size, changed, drop, ctx, where));
}

void unsubscribe(std::uint64_t id) {
    if (events_ready()) {
        g_host->unsubscribe(id);
    }
}

bool publish(const graft_topic* topic, const void* event, bool state) {
    if (!events_ready()) {
        say_no_events();
        return false;
    }
    return g_host->publish_topic(topic, event, state ? 1u : 0u) != 0;
}

bool add_timer(std::uint32_t first_ms, std::uint32_t every_ms, void (*run)(void*), void (*drop)(void*), void* ctx, const char* where, const std::shared_ptr<slot>& s) {
    if (wait_for_host([=, w = std::string{where}] { add_timer(first_ms, every_ms, run, drop, ctx, w.c_str(), s); })) {
        return true;
    }
    if (!events_ready() || !s->alive.load(std::memory_order_acquire)) {
        if (!events_ready()) {
            say_no_events();
        }
        drop(ctx);
        return settle(*s, 0);
    }
    return settle(*s, g_host->add_timer(first_ms, every_ms, run, drop, ctx, where));
}

// Заявки из статиков — хосту, когда он представился. Хост без событий их не получит: ждут
// дальше (в игре вход один; второй вход с хостом 0.6 бывает только в тестах).
void flush_pending_events() {
    if (pending_events().empty()) {
        return;
    }
    if (!events_ready()) {
        say_no_events();
        return;
    }
    std::vector<std::move_only_function<void()>> all = std::move(pending_events());
    pending_events().clear();
    for (auto& again : all) {
        again();
    }
}

} // namespace graft::detail

namespace graft::script {

void bind(void*, void*, void*) {}
void set_register_method(void*) {}
void note_context(void*) {}

bool available() {
    return g_host != nullptr;
}

void* find_class(const char* name) {
    return g_host ? g_host->find_class(name) : nullptr;
}

void note_global(const char*, void*) {
    // Реестр глобалей движка ведёт хост: он стоит на регистрации, плагин — нет.
}

void* find_global(const char* name) {
    return (g_host && g_host->find_global) ? g_host->find_global(name) : nullptr;
}

void* root() {
    return (g_host && g_host->script_root) ? g_host->script_root() : nullptr;
}

method find_method(void* class_desc, const char* name) {
    graft_method_info info{};
    if (g_host) {
        g_host->find_method(class_desc, name, &info);
    }
    return from_abi(info);
}

method find_method(const char* class_name, const char* name) {
    graft_method_info info{};
    if (g_host) {
        g_host->find_method_named(class_name, name, &info);
    }
    return from_abi(info);
}

bool register_method_late(const char* class_name, const char* name, void* impl, bool is_static,
                          bool marshalled) {
    return g_host && g_host->register_method_late(class_name, name, impl, is_static, marshalled);
}

void watch_object(void* self, void (*forget)(void*)) {
    if (g_host && g_host->watch_object) {
        g_host->watch_object(self, forget);
    }
}

void note_call_miss(const char* class_name, const char* name, void* self, const method& fn) {
    if (!g_host) {
        return;
    }
    const graft_method_info info{fn.impl, fn.desc, fn.flags, static_cast<uint8_t>(fn.executable)};
    g_host->note_call_miss(class_name, name, self, &info);
}

}  // namespace graft::script

namespace graft::detail {

// Падение внутри натива. Разбирать его должен хост: только у него есть реестр, по
// которому адрес трамплина превращается в «плагин X, натив Klass.Name».
void note_fault(void* impl, unsigned code, const void* at, const char* what) {
    if (g_host && g_host->note_fault) {
        g_host->note_fault(impl, code, at, what);
    }
}

}  // namespace graft::detail

namespace {
// Подписки, сделанные ДО того, как хост представился. Так бывает всегда, когда
// GRAFT_ON_TICK стоит в файле плагина: статические инициализаторы отрабатывают раньше
// graft_plugin_entry. Функция-локальная статика, а не переменная модуля, — порядок
// инициализации между единицами трансляции не определён.
std::vector<void (*)(float)>& pending_ticks() {
    static std::vector<void (*)(float)> all;
    return all;
}

// Обработчики on<loaded> и GRAFT_ON_LOAD — одной очередью, в порядке объявления. Те же причины,
// что у pending_ticks: регистрируются статическими инициализаторами, а звать их есть кому только
// в graft_plugin_entry.
struct load_call {
    void (*run)(void*);
    void (*drop)(void*); // nullptr — отпускать нечего (GRAFT_ON_LOAD)
    void*       ctx;
    std::string where;
};

std::vector<load_call>& pending_loads() {
    static std::vector<load_call> all;
    return all;
}

void run_plain(void* fn) {
    reinterpret_cast<void (*)()>(fn)();
}
}  // namespace

namespace graft::detail {
// После точки входа окно закрыто: врезка с движком на ходу — уже гонка. Отказ вслух, а не молча.
bool at_entry(void (*run)(void*), void (*drop)(void*), void* ctx, const char* where) {
    if (!run) {
        return false;
    }
    if (g_host) {
        if (drop) {
            drop(ctx);
        }
        g_host->log((std::string{"! "} + (graft_plugin_name_ ? graft_plugin_name_ : "plugin") + ": on<loaded> (" +
                     (where ? where : "?") + ") объявлен после точки входа плагина и не сработает — объявлять вне функций")
                        .c_str());
        return false;
    }
    pending_loads().push_back({run, drop, ctx, where ? where : ""});
    return true;
}
} // namespace graft::detail

namespace graft {

// Точка входа для плагина: своего потока у библиотеки нет, поэтому C++ просыпается там
// же, где живёт скрипт. Список держит хост — он один, и веером из натива GraftTick
// расходится он.
void on_tick(void (*fn)(float)) {
    if (!fn) {
        return;
    }
    if (g_host && g_host->add_tick) {
        g_host->add_tick(fn);
        return;
    }
    pending_ticks().push_back(fn);
}

// Устарело с 0.6.1: on<loaded>. Та же очередь — порядок с новыми объявлениями общий.
void on_load(void (*fn)()) {
    if (fn) {
        detail::at_entry(&run_plain, nullptr, reinterpret_cast<void*>(fn), "GRAFT_ON_LOAD");
    }
}

namespace detail {
tick_binder::tick_binder(void (*fn)(float)) {
    on_tick(fn);
}

load_binder::load_binder(void (*fn)()) {
    if (fn) {
        at_entry(&run_plain, nullptr, reinterpret_cast<void*>(fn), "GRAFT_ON_LOAD");
    }
}
}  // namespace detail

}  // namespace graft

namespace {

// Плоский снимок реестра. Строится один раз, живёт до конца процесса: хост держит на
// него указатели и перечитывает при каждой попытке отложенной регистрации.
const std::vector<graft_native_desc>& flatten() {
    static const std::vector<graft_native_desc> all = [] {
        std::vector<const graft::native*> ordered;
        for (const graft::native* n = graft::natives(); n; n = n->next) {
            ordered.push_back(n);
        }
        // Реестр складывается LIFO — разворачиваем, чтобы порядок совпадал с порядком
        // объявления в исходнике. От этого зависит, кто выиграет коллизию.
        std::vector<graft_native_desc> out;
        out.reserve(ordered.size());
        for (auto it = ordered.rbegin(); it != ordered.rend(); ++it) {
            const graft::native& n = **it;
            graft_native_desc d{};
            d.class_name = n.class_name;
            d.name = n.name;
            d.impl = n.impl;
            d.ret = n.ret;
            d.args = n.args;
            d.module = n.module;
            d.declare_as = n.declare_as;
            d.is_static = static_cast<uint8_t>(n.is_static);
            d.marshalled = static_cast<uint8_t>(n.marshalled);
            d.generate = static_cast<uint8_t>(n.generate);
            d.param_names = n.param_names;
            d.doc         = n.doc;
            out.push_back(d);
        }
        return out;
    }();
    return all;
}

}  // namespace

extern "C" __declspec(dllexport) uint32_t __cdecl graft_plugin_entry(const graft_host_api* host,
                                                                     graft_plugin_info* out) {
    if (!out) {
        return GRAFT_ERR_INTERNAL;
    }
    // Заголовок — ДО сверки: отказывая, плагин обязан назвать себя и свои числа, иначе
    // хосту нечего написать в журнал, кроме «?». Писать его безопасно при любом хосте:
    // раскладка заголовка заморожена (см. abi.h), а нативы отдаются только при согласии.
    out->size    = sizeof(graft_plugin_info);
    out->abi     = GRAFT_ABI_VERSION;
    out->layout  = GRAFT_LAYOUT_VERSION;
    out->name    = graft_plugin_name_;
    out->version = graft_plugin_version_;
    // host == nullptr — это генератор объявлений в обычном процессе: движка нет,
    // сервисы не понадобятся, заполняем только описание.
    if (host) {
        // Хост 0.5 (ABI тот же, без полей «С 0.6») — годится: события тогда недоступны
        // (detail::events_ready). Короче 0.5 — хост не наш.
        if (host->size < offsetof(graft_host_api, post) || host->abi != GRAFT_ABI_VERSION) {
            return GRAFT_ERR_ABI;
        }
        if (host->layout != GRAFT_LAYOUT_VERSION) {
            return GRAFT_ERR_LAYOUT;
        }
        g_host = host;
        // Подписки, сделанные статическими инициализаторами плагина, отдаём хосту
        // теперь — раньше отдавать было некому.
        for (void (*fn)(float) : pending_ticks()) {
            if (g_host->add_tick) {
                g_host->add_tick(fn);
            }
        }
        pending_ticks().clear();
        // on<loaded>: хост представился, значит, graft::hook и graft::log теперь живые. Без событий
        // хоста — сами, поэтому и на хосте старше 0.6. Только при настоящем хосте — генератор
        // объявлений (host == nullptr) движка не имеет.
        std::vector<load_call> loads = std::move(pending_loads());
        pending_loads().clear();
        for (const load_call& l : loads) {
            l.run(l.ctx);
            if (l.drop) {
                l.drop(l.ctx);
            }
        }
        // Объявленные подписки, таймеры и задания — после on<loaded>: врезки встают раньше.
        graft::detail::flush_pending_events();
    }

    const std::vector<graft_native_desc>& all = flatten();
    out->count = static_cast<uint32_t>(all.size());
    out->natives = all.data();
    return GRAFT_OK;
}
