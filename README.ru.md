# AEHD-NTVDM

[English](README.md) | **Русский**

Неофициальный форк [Google Android Emulator Hypervisor Driver (AEHD)](https://github.com/google/android-emulator-hypervisor-driver), адаптированный для аппаратного ускорения [NTVDMx64](https://github.com) на 64-битных версиях Windows (процессоры **AMD** и **Intel**).

## Основные изменения по сравнению с оригинальным AEHD
* Добавлен слой совместимости с IOCTL-интерфейсом Intel HAXM (`\\.\HAX`, `\\.\AEHD_NTVDM`, `haxm_compat.c` / `haxm_compat.h`). Старое имя `\\.\gvm` отключено, чтобы не конфликтовать с Android Emulator.
* Реализована поддержка работы NTVDMx64 на процессорах **AMD (SVM)** и **Intel (VMX)** в рамках единого бинарного файла `aehd_ntvdm.sys`.
* Добавлена динамическая маршрутизация слотов физической памяти (сплошной базовый блок 640 КБ с автоматическим переходом на постраничное разбиение для EMS/лоадеров, расщепление перекрывающихся регионов XMS/DPMI и поддержка `HAX_CAP_RAM_FAULTISMMIO` для планарного EGA/VGA).
* Исправлена обработка дескрипторов сегментов, реального/V86 режимов и возврата инструкций `BOP` (`#UD`) для корректной работы 16-битных и 32-битных DOS-приложений (включая расширители Phar Lap, DOS/4GW и GDI-драйверы).

## Требования
* 64-битная Windows 7 / 8.1 / 10 / 11.
* Процессор с поддержкой аппаратной виртуализации (**AMD-V / SVM** или **Intel VT-x**), включённой в BIOS/UEFI.
* Отключённый Hyper-V, Песочница Windows (Windows Sandbox) и Изоляция ядра / Целостность памяти (Core Isolation / Memory Integrity), так как драйвер напрямую использует VT-x/SVM.
* Включённый режим тестовой подписи драйверов (`bcdedit /set testsigning on` с отключённым Secure Boot) или подпись собственным сертификатом.
* Установленный [NTVDMx64](https://github.com/leecher1337/ntvdmx64) (сборка с поддержкой HAXM).

## Установка

### Автоматическая (рекомендуется)
Запустите `install.bat` из папки с файлами драйвера (`aehd_ntvdm.sys` и `aehd_ntvdm.cer`) — скрипт сам запросит права администратора и выполнит все шаги:
1. Установит тестовый сертификат `aehd_ntvdm.cer` в хранилища **«Доверенные корневые центры сертификации»** и **«Доверенные издатели»**.
2. Остановит запущенные процессы `ntvdm.exe` и конфликтующие службы HAXM (`IntelHaxmNtvdm`, `intelhaxm`), переведя стандартный `intelhaxm` в ручной запуск.
3. Скопирует `aehd_ntvdm.sys` в `%SystemRoot%\System32\drivers\` и зарегистрирует службу ядра `IntelHaxmNtvdm` (`start= system`).
4. Запустит драйвер и выведет его статус.

### Ручная (через командную строку от имени администратора)
1. Импортируйте тестовый сертификат:
   ```cmd
   certutil -addstore -f "Root" aehd_ntvdm.cer
   certutil -addstore -f "TrustedPublisher" aehd_ntvdm.cer
   ```
2. Скопируйте файл драйвера:
   ```cmd
   copy /Y aehd_ntvdm.sys "%SystemRoot%\System32\drivers\aehd_ntvdm.sys"
   ```
3. Создайте и запустите службу ядра:
   ```cmd
   sc create IntelHaxmNtvdm binPath= "System32\drivers\aehd_ntvdm.sys" type= kernel start= system error= normal
   sc start IntelHaxmNtvdm
   ```

## Удаление

### Автоматическое
Запустите `uninstall.bat` из папки с дистрибутивом — скрипт завершит `ntvdm.exe`, остановит и удалит службу `IntelHaxmNtvdm`, удалит файл драйвера из `System32\drivers\` и очистит тестовый сертификат по его серийному номеру.

### Ручное
```cmd
sc stop IntelHaxmNtvdm
sc delete IntelHaxmNtvdm
del /F /Q "%SystemRoot%\System32\drivers\aehd_ntvdm.sys"
```
*(Если файл драйвера заблокирован в памяти, он удалится или освободится после перезагрузки Windows).*

## Сборка из исходного кода
1. Установите **Visual Studio** (с компонентами C++ для классических приложений) и **Windows Driver Kit (WDK)** соответствующей версии.
2. Откройте решение драйвера в Visual Studio, выберите конфигурацию `Release` и платформу `x64`.
3. Выполните сборку проекта — на выходе будет получен подписанный тестовым сертификатом бинарный файл `aehd_ntvdm.sys`.

## Лицензия и атрибуция
* Основано на [Android Emulator Hypervisor Driver](https://github.com/google/android-emulator-hypervisor-driver) (Copyright (c) 2019 Google LLC, лицензия GPLv2).
* Определения структур интерфейса HAXM (`vcpu_state.h`, `haxm_compat.h`) основаны на [Intel HAXM](https://github.com/intel/haxm) (Copyright (c) Intel Corporation, лицензия BSD 3-Clause).
