# GLib and D-Bus code on the all-other platform

Read on demand from `AGENTS.md` "## Coding Style", before writing GLib,
GObject, GIO or D-Bus code.

## Prefer cppgir wrappers over the GLib C API

When implementing all-other-platform code with GLib, GObject, or GIO, use the
generated cppgir C++ bindings under `gi::repository` as much as possible.
Prefer their `GLib`, `GObject`, and `Gio` types, ownership handling, results,
and callbacks over raw `g_*`, `g_object_*`, and `g_io_*` APIs. Use the C API
only when cppgir does not expose the required functionality or at a narrow
interop boundary that genuinely requires raw GLib types, and keep that raw
API surface as small as possible.

## Generate typed D-Bus bindings from introspection XML

For a D-Bus interface known at build time, prefer the CMake `generate_dbus`
function from `cmake/external/glib/generate_dbus.cmake` over handwritten
`GDBusProxy` calls, stringly typed method and signal names, or manually
maintained C wrappers. Its signature is:

```cmake
generate_dbus(
    target_name
    interface_prefix
    namespace
    interface_file)
```

`target_name` is the existing target that will use the bindings,
`interface_prefix` is the common D-Bus interface prefix passed to
`gdbus-codegen`, `namespace` names the generated API, and `interface_file` is
the D-Bus introspection XML file. Include the helper and call it inside the
all-other-platform branch:

```cmake
include(${cmake_helpers_loc}/external/glib/generate_dbus.cmake)
generate_dbus(
    my_target
    org.example.
    Example
    ${src_loc}/platform/linux/org.example.Service.xml)
```

The helper runs `gdbus-codegen`, generates proxy, skeleton, and object-manager
types, produces GIR metadata, wraps that metadata with cppgir, and links the
result into `target_name`. Consume the resulting typed API from
`gi::repository::Example` (using the namespace argument from the example);
do not edit or separately list files under the build `gen` directory. Use
generic GLib D-Bus calls only when the interface is genuinely dynamic or
cannot be represented by suitable introspection XML.
