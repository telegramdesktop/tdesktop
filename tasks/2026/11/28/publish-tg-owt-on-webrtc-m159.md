# Publish tg_owt on WebRTC M159 to its calls-engine branch

No Telegram code changes: this task moved tg_owt, the CMake build of WebRTC
that the calls link, from WebRTC M123 to WebRTC M159 on a new branch,
calls-engine, of https://github.com/desktop-app/tg_owt. Its master stays on
M123. prepare.py, the Docker recipe and the snap still pin master's "Reject
duplicate keys in STUN dictionary updates." (2026-11-22), the revision the
branch starts from.

What the branch carries above that revision:

- "Update: Copy updated sources (M159+patches).": the 17 mirrored WebRTC
  directories under src/ are the tip of branch telegram-m159 of
  ali-fareed/webrtc ("TGCALLS PATCH: Opus DRED", 2026-11-26), byte for
  byte. That tip is the M159 branch point (branch-heads/8154) plus nine
  Telegram patches:
  - reflector candidates, and accepting them on ports below 1024;
  - the RtpTransport::ProcessRtpPacket hook;
  - using the frame decryptor whenever one is set;
  - the external transport security and undemuxable packet seams;
  - releasing an unnegotiated sctp_mid on rollback;
  - disable_payload_type_demuxing;
  - H.265 without aggregation packets;
  - Opus DRED.
- 34 of the 113 tg_owt commits made since the M123 copy, re-applied one per
  commit with their original author, date and message. They cover BSD,
  macOS, X11 and Wayland fixes, dlopen of libgbm and libdrm, external Opus,
  OpenH264 and libSRTP, the earlier Windows and MSVC fixes, and "Reject
  stream params with empty ssrc groups.", which M159 lacks. 46 are dropped
  because M159 or telegram-m159 already has them or made them obsolete,
  among them the other security backports of 2026. The remaining 33 changed
  only build files or third-party state, which the branch keeps unchanged.
- 22 new commits:
  - M159 source lists for every platform (CMake), and on macOS the
    exported target now weak-links ScreenCaptureKit.framework;
  - Abseil LTS 20260817.0;
  - libsrtp v2.8.0, for the cryptex API M159 uses. It is the release
    Chromium's M159 copy is, which M159's SRTP code is tested against;
  - libdrm, opened with dlopen, now loaded once for all Wayland capture
    streams;
  - Cisco SFrame as a new submodule, built with its OpenSSL 3 backend
    (the peer connection code needs modules/sframe);
  - the crc32c submodule removed, since dcSCTP uses absl/crc now;
  - Opus 1.5 or later required;
  - compile-only fixes: libvpx's public include paths, RtpPacketInfo's
    operator== and a missing include for MSVC, PortInterface and the echo
    detector's isfinite for GCC, and two PipeWire sources that needed
    PipeWire 1.5.81 and 0.3.65 headers.
  libyuv, pffft and rnnoise are unchanged.

It needs libopus 1.5 or later with the DRED API. The recipes' Opus 1.6.1
with DRED ("Update Opus to 1.6.1 with deep redundancy") provides it.

How it was built:

- Windows: Win32 Debug and Release with the settings of prepare.py's tg_owt
  stage: MSVC 19.44 from Visual Studio 18's vcvars32, Ninja Multi-Config,
  TG_OWT_SPECIAL_TARGET=win, audio backends off, the static runtime and the
  recipes' include paths. There were no compiler or linker errors. Only the
  static library was built, and nothing on Windows links it yet.
- Linux: the Docker recipe's webrtc stage, rendered with gen_dockerfile.py's
  defaults (Rocky Linux 8, GCC 15.2.1 with -fhardened, LTO, build type None,
  PipeWire 0.3.62, Opus 1.6.1), built and installed. Only its git fetch was
  replaced by the candidate tree. A small consumer then:
  - found the installed package with find_package(tg_owt) and linked
    through tg_owt::tg_owt alone;
  - created a peer connection factory the way tgcalls development's
    InstanceV2ReferenceImpl does (EnableMedia with the default Opus
    factories, then CreateModularPeerConnectionFactory);
  - read the Opus send and receive capabilities and made an Opus offer;
  - tore everything down without a crash.
  No call was made, and DRED was not exercised.
- Snap: the webrtc part itself was not built, because this host has no
  snapcraft and no gnome-core26-sdk. A settings rehearsal of the part ran
  in an ubuntu:26.04 container: GCC 15.2.0, CMake 4.2.3, every part's build
  packages, the part's math.h CXXFLAGS addition, Ninja, Release and prefix
  /usr. The staged dav1d, opus (1.6.1 with DRED), patches, ffmpeg and
  mozjpeg parts were built first with their own settings. The rehearsal
  built, installed and staged tg_owt without an error, and the same
  consumer linked against the staged package and ran. Ubuntu packages
  stood in for the SDK's content, and the candidate tree for the part's
  git source.

Not built:

- macOS: the x86_64 and arm64 source lists and cmake/libsdkmacos.cmake were
  edited from the M159 tree but never compiled;
- Windows x64 and arm64;
- the BSDs: their code paths are carried but were never compiled;
- Linux on architectures other than x86_64;
- the snap part itself (only the rehearsal above);
- any Windows link: the first M159 link on Windows is Telegram's own.

What the switch task,
2026/11/28/switch-telegram-to-tgcalls-development-and-tg-owt-m159, takes
over:

- Move the three tg_owt pins (prepare.py's tg_owt stage, the Docker webrtc
  stage and the snap webrtc part) to the published calls-engine tip.
- Give lib_tgcalls the Opus include directory. tgcalls development's
  group/GroupOpusDred.cpp includes opus_interface.h, whose opus_inst.h
  includes <opus.h> and the other libopus headers and holds an
  OpusDREDDecoder pointer. cmake/external/webrtc links Opus only as
  LINK_ONLY, and the exported tg_owt target keeps Opus private.
- Keep linking out/Debug only for Debug and out/Release otherwise. NDEBUG
  decides RTC_DCHECK_IS_ON, which changes class layouts in headers tgcalls
  includes (FieldTrials::get_value_called_ is new in M159). Never define
  DCHECK_ALWAYS_ON on one side only.
- macOS: weak-link ScreenCaptureKit.framework, which
  screen_capturer_sck.mm and sck_picker_handle.mm now need. The exported
  tg_owt target carries that link, but cmake/external/webrtc links the
  archive directly, so the app's own weak link in cmake/options_mac.cmake
  must stay. The SDK classes are now RTCNativeVideoDecoder and
  RTCNativeVideoEncoder, and RTCDefaultVideoEncoderFactory is an .mm file.
- Linux and packaged builds get everything through the exported target.
  tg_owt::libsframe (with OpenSSL 3) is new, and libcrc32c is gone. A
  system Abseil is used only at 20260107 or later, and a system libsrtp2
  only at 2.8.0 or later; otherwise the bundled copies are used. pkg-config
  opus>=1.5 and OpenSSL 3.0 or later are required.
- Keep WebRTC's Cryptex policy at its default, kDisabled, as tgcalls
  development does. With Cryptex negotiated and RFC 6904 encrypted header
  extensions both active, libsrtp 2.8.0 drops such packets and is not
  memory safe on that receive path, as in Chromium M159; and a system
  libsrtp 2.8.1 or later rejects the setup M159 then asks for.
- cmake/external/webrtc needs no new compile definition, and no new Windows
  system library was identified. Secur32 stays; its comment there is
  stale. tg_owt does not build the dav1d AV1 decoder, so enabling tgcalls'
  AV1 support would need it added.

The patch record lists each telegram-m159 patch and each tg_owt commit since
the M123 copy as kept, dropped or replaced, with the reason. For every drop
it names the M159 code that has the change or makes it obsolete. The record,
the build logs and the review live in the AI task
2026/11/28/publish-tg-owt-on-webrtc-m159.
