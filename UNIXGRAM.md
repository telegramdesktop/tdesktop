# Unixgram

Неофициальный клиент на базе Telegram Desktop. Лицензия GPLv3 (файлы LICENSE и LEGAL сохраняются).

## Как применить изменения
    git clone --recursive https://github.com/telegramdesktop/tdesktop.git unixgram
    cd unixgram
    git checkout f799b4f5261d82b36e64f1984f9527d305ec0f79
    git submodule update --init --recursive
    git apply /путь/к/unixgram.patch

## Перед сборкой
1. Ник разработчика alienc уже подставлен.
2. Получите свои api_id и api_hash на https://my.telegram.org. Никому их не передавайте.

## Сборка
Следуйте docs/building-win.md, docs/building-mac.md или docs/building-linux.md.
К параметрам настройки добавьте:
    -D TDESKTOP_API_ID=ваш_id -D TDESKTOP_API_HASH=ваш_hash -D DESKTOP_APP_DISABLE_AUTOUPDATE=ON
Последний параметр отключает автообновление, чтобы оно не заменило ваше приложение официальным.

## Что ещё не переделано
Значки в системном трее, часть значков Linux и тексты интерфейса, где упоминается Telegram.
Сборка не проверялась.
