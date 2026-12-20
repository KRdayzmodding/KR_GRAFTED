# Вход хоста: перенаправления hid.dll и диск C:

Хост входит в процесс под именем `hid.dll` ([SRC/dll/proxy.cpp](../../SRC/dll/proxy.cpp)).
Почему именно hid, записано в самом файле. Здесь — один вопрос: **куда ведут 47
перенаправлений и что будет, если Windows стоит не на C:**.

Снято 2026-11-29 на Windows 11 10.0.26300, x64. Исполнялось на этой машине, не на DayZ:
отдельные DLL и exe с одним перенаправлением, собранные clang-cl.

## Как сейчас

Каждый экспорт — перенаправление линкером на абсолютный путь:

```cpp
#pragma comment(linker, "/export:HidD_FlushQueue=C:\\Windows\\System32\\hid.HidD_FlushQueue")
```

В таблице экспорта это строка `ForwardedTo: C:\Windows\System32\hid.HidD_FlushQueue`.
Загрузчик разрешает её, когда exe импортирует функцию, — то есть при старте процесса:
`DayZ_x64.exe`, `DayZDiag_x64.exe` и `DayZServer_x64.exe` импортируют `HidP_*` статически.
Комментарий в `proxy.cpp` признаёт допущение: «System-каталог на C: в наших установках».

## Опыт

Три DLL с одним экспортом `HidD_Hello`, перенаправленным на:

| DLL | `ForwardedTo` |
|---|---|
| `ctl` | `C:\Windows\System32\hid.HidD_Hello` — как сейчас |
| `bad` | `Z:\Nope\hid.HidD_Hello` — Windows не там, где ждём |
| `gr` | `\\.\GLOBALROOT\SystemRoot\System32\hid.HidD_Hello` |

Две проверки на каждую:

1. **Динамически:** `LoadLibrary` + `GetProcAddress("HidD_Hello")`.
2. **Статически, как у игры:** exe, слинкованный с `.lib` этой DLL и берущий адрес
   `HidD_Hello`; запуск из лаунчера с `SetErrorMode(SEM_FAILCRITICALERRORS)` (иначе вместо
   кода выхода — окно загрузчика), код выхода через `GetExitCodeProcess`.

| DLL | `GetProcAddress` | старт exe со статическим импортом |
|---|---|---|
| `ctl` | `0x7FFD950559B0` | запустился, адрес тот же |
| `bad` | `NULL`, `GetLastError() = 127` | **не запустился**: `0xC0000139` (`STATUS_ENTRYPOINT_NOT_FOUND`) |
| `gr` | `0x7FFD950559B0` | запустился, адрес тот же |

## Выводы

- Если `C:\Windows\System32\hid.dll` нет, exe со статическим импортом из нашей hid.dll
  **не стартует вовсе**: не «игра без graft», а игра не запускается. Подтверждено опытом
  выше на модели; на настоящем exe DayZ не запускалось.
- `\\.\GLOBALROOT\SystemRoot\System32\` ведёт в настоящий System32 независимо от буквы
  диска: адрес функции совпал с путём через `C:\Windows`. Подтверждено опытом.
- Исправление — текстовая замена префикса в 47 строках `proxy.cpp`, кода не прибавляется.
  Подход из [nathan-baggs/gems](https://github.com/nathan-baggs/gems) (`GetSystemDirectory`
  при запуске и своя заглушка на каждый экспорт) решает то же 47 функциями — не нужен.

## Как поменять и проверить

```cpp
#pragma comment(linker, "/export:HidD_FlushQueue=\\\\.\\GLOBALROOT\\SystemRoot\\System32\\hid.HidD_FlushQueue")
```

```sh
llvm-readobj --coff-exports out/release/graft/hid.dll | grep ForwardedTo   # 47 строк, все через GLOBALROOT
```

Затем — старт сервера и розничного клиента на стенде: процесс поднялся, в журнале хоста
есть строка входа.

## Не выяснено

- **Не запускалось на настоящем DayZ.** Опыт — на своих exe и DLL. Закрывается стартом
  `DayZServer_x64.exe` и `DayZ_x64.exe` с пересобранной hid.dll.
- **Реакция BattlEye и антивирусов на перенаправление через `GLOBALROOT`.** На клиенте с BE
  наша hid.dll блокируется и так ([client.md](client.md)), но сервер с BE и сторонние
  антивирусы не проверялись. Закрывается тем же стартом на сервере с BE.
- **Обратный случай: где `C:\Windows` работает сегодня, а `GLOBALROOT` не проверен** —
  сервер или клиент под Wine/Proton. Закрывается стартом на таком стенде.
- **Две Windows на одной машине**, когда на C: стоит другая: сейчас перенаправление уходит в
  чужой System32. По аналогии с опытом `bad` — не проверялось.
- Сколько игроков реально ставят Windows не на C:, неизвестно. В issues репозитория на
  2026-11-29 по `0xC0000139`, «entry point», «точка входа», «hid.dll», «не запускается» —
  ничего; Discussions не смотрели.
