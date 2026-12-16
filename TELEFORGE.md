# Teleforge Desktop · Personal Telegram accounts on Arch Linux

## Installation

Run these commands in Bash on x86-64 Arch Linux. Start from a working Wayland or X11 desktop. Teleforge is an unofficial client for existing accounts.

### Install dependencies

SDL2 and DejaVu Sans draw the window. The curl package supplies libcurl.so for legacy Bot API support. Neither the curl executable nor jq is invoked by Teleforge. CMake and Ninja build TDLib once.

```bash
sudo pacman -Syu --needed git rust gcc binutils cmake ninja gperf openssl zlib pkgconf sdl2-compat sdl2_ttf ttf-dejavu wayland libx11 libxkbcommon curl ca-certificates
```

### Build Telegram’s TDLib 1.8.72

This is a substantial native build. The pinned official source builds a shared library under your home directory, not a second desktop client. Reduce parallelism to 1 on low-memory systems. Skip this step if a compatible libtdjson.so is already installed system-wide.

```bash
(
  set -e
  work=$(mktemp -d)
  git -C "$work" init -q
  git -C "$work" fetch --depth=1 https://github.com/tdlib/td.git ba53e6aefe05047ca11c476bfad519c5d580e7d5
  git -C "$work" checkout --detach FETCH_HEAD
  cmake -S "$work" -B "$work/build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DTD_INSTALL_STATIC_LIBRARIES=OFF \
    -DCMAKE_INSTALL_PREFIX="$HOME/.local/opt/teleforge-tdlib" \
    -DCMAKE_INSTALL_LIBDIR=lib
  cmake --build "$work/build" --target tdjson --parallel 2
  cmake --install "$work/build"
  test -f "$HOME/.local/opt/teleforge-tdlib/lib/libtdjson.so"
  printf 'Build directory (can now be removed): %s\n' "$work"
)
```

### Download Teleforge

Once the branch is published, use a sparse checkout to skip upstream Desktop sources. If you have the Arena working tree, start at its root instead.

```bash
git clone --depth 1 --filter=blob:none --sparse --branch arena/9b6856ae-tdesktoponrust https://github.com/Maksim645-cuber/tdesktopONRUST.git
cd tdesktopONRUST
git sparse-checkout set src guide
```

## Build & strip

Cargo fetches the pinned Rust JSON dependency from GitHub. The local TDLib binding links libtdjson.so. The build detects the per-user installation above and embeds its library search path. For another location set `TDLIB_LIB_DIR` to the absolute library directory before building. Do not install a binary linked to a user-writable library directory system-wide.

```bash
cargo test --locked && cargo build --release --locked
strip --strip-all target/release/teleforge
ls -lh target/release/teleforge
ldd target/release/teleforge
```

Release settings use size optimization, fat LTO, one codegen unit, abort-on-panic and symbol stripping. The explicit strip is optional. The executable requires its shared libraries; its file size does not include them.

## Verify installation

Check that ldd shows no missing libraries. These tests need no phone number or token. They initialize TDLib, test the HTTPS handle and Rust JSON parser, then draw one frame and close.

```bash
./target/release/teleforge check && ./target/release/teleforge gui --smoke
```

Expected final line: `OK: native window and message thread rendered`

The isolated tests also exercise the real TDLib phone prompt using disposable test parameters and check notebook input and persistence. They do not request a login code.

```bash
SDL_VIDEODRIVER=dummy cargo test --locked -- --ignored --test-threads=1
```

For display problems prefix the launch command with `SDL_VIDEODRIVER=wayland` or `SDL_VIDEODRIVER=x11`. For X11 fallback on Wayland install `sudo pacman -S --needed xorg-xwayland`.

## Sign in

### Register your Telegram application

Open https://my.telegram.org/apps and obtain your own application API ID and hash. These are not a bot token, phone verification code or account password. Enter the application values privately at these prompts each time you launch. Do not paste credentials into chat or commit them to Git.

```bash
(
  read -rp 'Telegram API ID: ' TELEGRAM_API_ID
  read -rsp 'Telegram API hash: ' TELEGRAM_API_HASH; echo
  export TELEGRAM_API_ID TELEGRAM_API_HASH
  ./target/release/teleforge gui --account
)
```

### Verify your account

Enter your phone number including + and country code, without spaces. Click Continue. Type the code Telegram sends to your existing app or another delivery method. If requested, complete email verification and enter your two-step verification password. Codes and passwords are masked. The client waits for TDLib to confirm authorization before displaying chats.

### Read and send messages

Select a conversation to request recent history. Type a message, then press Enter or click Send. Check the status bar for connection and send errors. Pending is not proof of delivery. The first live test should be a harmless message to your own Saved Messages if it appears in the list.

### Resume or log out

Closing the window preserves the TDLib session. Relaunch with the same application credentials and Linux user. TDLib stores its database under `~/.local/share/teleforge/session/` or `$XDG_DATA_HOME/teleforge/session/`. The directory is restricted to its owner (0700); no extra database passphrase is configured. Protect the device and never share or commit this directory.

Click Log out in the sidebar, then confirm Log out. Wait for Session closed before exiting. This requests server logout and resets the TDLib session, not the local notebooks. Restart to sign in again. If the machine is lost, revoke its session from Telegram Settings → Devices on another trusted device.

### Other modes

Run `./target/release/teleforge` for local plaintext notebooks. Sign in opens the personal flow when the API environment variables are present. The separate `gui --bot` mode and bot CLI commands use `TELEGRAM_BOT_TOKEN`. Run `./target/release/teleforge --help` to list commands.

## Architecture

`src/account.rs` handles TDLib authorization states, incoming updates, recent history, outgoing message status and session shutdown. `src/tdjson` is the Rust wrapper for the official TDLib JSON C interface. TDLib handles MTProto, account authentication and persistence. No custom cryptography is used.

`src/desktop.rs` manages login, chat selection and drafts. `src/sdl.rs` owns native resources. TDLib workers perform account networking; the GUI polls their queue without blocking. `src/transport.rs` links libcurl for the separate Bot API. Rust parses JSON in process. No runtime subprocesses are needed.

## Port coverage

### Implemented

Existing personal accounts, phone and code authentication, optional email and password steps, session resume, confirmed logout, up to 80 initial conversations and recent text history (requests of up to 50 messages, 100 retained in memory per chat), live updates, text sending, local notebooks and bot mode.

### Limitations

No registration, QR or passkey login, premium purchase flow, full history pagination, secret chats, media playback, calls or notifications. The upstream C++ desktop tree is not linked. Live authentication, delivery, session restoration and Arch graphics still require verification on your machine.
