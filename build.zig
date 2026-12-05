//! Whisker: one small native executable per platform, no dependencies
//! beyond the OS (Windows) or GTK 3 (Linux).
//!
//!   zig build                                  this machine, debug
//!   zig build -Doptimize=ReleaseSmall          release
//!   zig build -Dtarget=x86_64-windows-gnu      Windows exe from any host
//!   zig build test                             unit tests
//!
//!   src/*.cpp ──► whisker_core (static lib) ──► whisker        (src/main.cpp)
//!                      │                   └──► another edition, via
//!                      │                        b.dependency("whisker")
//!   same sources + WHISKER_TESTS ─────────────► whisker_tests  (zig build test)
//!
//! Linux links the system's GTK 3 (pkg-config), so that build runs on Linux.
const std = @import("std");

const VERSION = @import("build.zig.zon").version;

/// Folders of the portable core, relative to the build root.
const CORE_DIRS = [_][]const u8{ "src", "src/app", "src/devices", "src/drivers", "src/protocol", "src/update", "src/view" };
const WINDOWS_DIR = "src/platform/windows";
const LINUX_DIR = "src/platform/linux";
const MAIN = "src/main.cpp";
const RC = "src/platform/windows/whisker.rc";
const TEST_DIR = "tests";

const WINDOWS_LIBS = [_][]const u8{
    "user32",  "gdi32",   "shell32", "ole32", "oleaut32", "uuid",     "advapi32", "d2d1",    "dwrite",   "dwmapi",
    "winhttp", "bcrypt",  "hid",     "setupapi", "cfgmgr32", "bthprops", "shlwapi",  "version", "comctl32", "comdlg32",
    "dbghelp", "imm32",
};
const LINUX_LIB_DIR = "/usr/lib/x86_64-linux-gnu";
/// The system's own header folders: they hold its glibc headers too.
/// fontconfig's header sits right in the first one.
const LINUX_SYSTEM_INCLUDES = [_][]const u8{ "/usr/include", "/usr/include/x86_64-linux-gnu" };
const PKG_CONFIG = [_][]const u8{"pkg-config"};
const LINUX_LIBS = [_][]const u8{ "gtk+-3.0", "fontconfig" };

/// No exceptions, no RTTI (PORTING.md); `#embed` is the stand-in for
/// Rust's include_str!, resolved from the build root.
const CXX_FLAGS = [_][]const u8{
    "-std=c++23",          "-fno-exceptions",   "-fno-rtti",      "-Wall", "-Wextra",
    "-Wno-c23-extensions", "-ffunction-sections", "-fdata-sections",
};

const Tests = enum { without, with };

pub fn build(b: *std.Build) void {
    const target = b.standardTargetOptions(.{});
    const optimize = b.standardOptimizeOption(.{});

    // The library an edition links: everything but `main`.
    const core = b.addLibrary(.{ .name = "whisker_core", .linkage = .static, .root_module = module(b, target, optimize, .without) });
    core.installHeadersDirectory(b.path("src"), "", .{ .include_extensions = &.{ ".hpp", ".inc", ".h" } });
    b.installArtifact(core);

    const exe = b.addExecutable(.{ .name = "whisker", .root_module = shell(b, target, optimize) });
    exe.root_module.addCSourceFiles(.{ .files = &.{MAIN}, .flags = &CXX_FLAGS });
    exe.root_module.linkLibrary(core);
    finish(b, exe);
    b.installArtifact(exe);

    // The unit tests: the same sources with their TEST blocks compiled in.
    const tests = b.addExecutable(.{ .name = "whisker_tests", .root_module = module(b, target, optimize, .with) });
    tests.root_module.addCSourceFiles(.{ .files = sources(b, &.{TEST_DIR}), .flags = &CXX_FLAGS });
    b.installArtifact(tests);

    const run_tests = b.addRunArtifact(tests);
    run_tests.setCwd(b.path(""));
    run_tests.addPassthruArgs();
    b.step("test", "Run the unit tests").dependOn(&run_tests.step);
}

/// A module with the C++ settings every part shares, and no sources yet.
fn shell(b: *std.Build, target: std.Build.ResolvedTarget, optimize: std.builtin.Optimize) *std.Build.Module {
    const m = b.createModule(.{
        .target = target,
        .optimize = optimize,
        .link_libcpp = true,
        .strip = optimize != .debug,
        // UBSan's runtime would be the largest thing in the exe.
        .sanitize_c = .off,
    });
    m.addIncludePath(b.path("src"));
    m.addEmbedPath(b.path(""));
    m.addCMacro("WHISKER_VERSION", b.fmt("\"{s}\"", .{VERSION}));
    // `#ifndef NDEBUG` is Rust's cfg(debug_assertions): the demo and
    // test switches exist in debug builds only. Zig leaves NDEBUG out
    // of ReleaseSafe, which would ship them.
    if (optimize != .debug) {
        m.addCMacro("NDEBUG", "1");
    }

    if (target.result.os.tag == .windows) {
        for ([_][]const u8{ "NOMINMAX", "WIN32_LEAN_AND_MEAN", "UNICODE", "_UNICODE" }) |name| {
            m.addCMacro(name, "1");
        }
        for (WINDOWS_LIBS) |lib| {
            m.linkSystemLibrary(lib, .{});
        }
        return m;
    }

    // With a glibc version in the target (`-Dtarget=x86_64-linux-gnu.2.35`,
    // so the file runs on older systems) Zig no longer looks into the
    // system's own library folder.
    m.addLibraryPath(b.graph.cwdRelativePath(LINUX_LIB_DIR));
    systemLibs(b, m);
    return m;
}

/// Links `LINUX_LIBS` as pkg-config describes them, with one change: the
/// system's own include folders are searched after Zig's libc headers.
///
/// pkg-config may name them among GTK's folders (Ubuntu 22.04 does:
/// -I/usr/include/x86_64-linux-gnu), and then the system's glibc
/// headers replace half of Zig's:
///
///   Zig's <stdio.h> ──► <bits/types/...>  found in /usr/include first
///                                         = another glibc version
fn systemLibs(b: *std.Build, m: *std.Build.Module) void {
    const INCLUDE = "-I";
    const LIB = "-l";

    var cflags = std.mem.tokenizeAny(u8, b.run(&(PKG_CONFIG ++ [_][]const u8{"--cflags-only-I"} ++ LINUX_LIBS)), " \r\n");
    while (cflags.next()) |flag| {
        if (!std.mem.startsWith(u8, flag, INCLUDE)) {
            continue;
        }
        const dir = flag[INCLUDE.len..];
        if (systemDir(dir)) {
            continue;
        }
        m.addSystemIncludePath(b.graph.cwdRelativePath(dir));
    }
    for (LINUX_SYSTEM_INCLUDES) |dir| {
        m.addAfterIncludePath(b.graph.cwdRelativePath(dir));
    }

    var libs = std.mem.tokenizeAny(u8, b.run(&(PKG_CONFIG ++ [_][]const u8{"--libs-only-l"} ++ LINUX_LIBS)), " \r\n");
    while (libs.next()) |flag| {
        if (!std.mem.startsWith(u8, flag, LIB)) {
            continue;
        }
        m.linkSystemLibrary(flag[LIB.len..], .{ .use_pkg_config = .no });
    }
}

fn systemDir(dir: []const u8) bool {
    for (LINUX_SYSTEM_INCLUDES) |system| {
        if (std.mem.eql(u8, std.mem.trimEnd(u8, dir, "/"), system)) {
            return true;
        }
    }
    return false;
}

/// The core and one platform backend, with or without the tests in them.
fn module(b: *std.Build, target: std.Build.ResolvedTarget, optimize: std.builtin.Optimize, tests: Tests) *std.Build.Module {
    const m = shell(b, target, optimize);
    const windows = target.result.os.tag == .windows;

    m.addCSourceFiles(.{ .files = sources(b, &CORE_DIRS), .flags = &CXX_FLAGS });
    m.addCSourceFiles(.{ .files = sources(b, &.{if (windows) WINDOWS_DIR else LINUX_DIR}), .flags = &CXX_FLAGS });

    if (tests == .with) {
        m.addCMacro("WHISKER_TESTS", "1");
    }
    return m;
}

/// Exe-only settings: icon and version resource, no console, small file.
fn finish(b: *std.Build, exe: *std.Build.Step.Compile) void {
    exe.link_gc_sections = true;
    if (exe.rootModuleTarget().os.tag != .windows) {
        return;
    }

    var parts = std.mem.splitScalar(u8, VERSION, '.');
    const commas = b.fmt("{s},{s},{s},0", .{ parts.next().?, parts.next().?, parts.next().? });
    exe.root_module.addWin32ResourceFile(.{
        .file = b.path(RC),
        .flags = &.{ b.fmt("/DVERSION_COMMAS={s}", .{commas}), b.fmt("/DVERSION_TEXT=\"{s}\"", .{VERSION}) },
    });
    exe.subsystem = .windows;
}

/// Every `.cpp` directly inside `dirs` (not `main.cpp`), sorted, so a
/// new file needs no change here.
fn sources(b: *std.Build, dirs: []const []const u8) []const []const u8 {
    const io = b.graph.io;
    var found: std.ArrayList([]const u8) = .empty;

    for (dirs) |dir| {
        // A file added to the folder configures the build again.
        b.dependOnDirectoryContents(b.path(dir));
        var handle = b.root.openDir(io, dir, .{ .iterate = true }) catch |err| {
            std.debug.panic("cannot list {s}: {t}", .{ dir, err });
        };
        defer handle.close(io);

        var it = handle.iterate();
        while (it.next(io) catch @panic("cannot read a source folder")) |entry| {
            if (entry.kind != .file or !std.mem.endsWith(u8, entry.name, ".cpp")) {
                continue;
            }
            const path = b.fmt("{s}/{s}", .{ dir, entry.name });
            if (std.mem.eql(u8, path, MAIN)) {
                continue;
            }
            found.append(b.graph.arena, path) catch @panic("OOM");
        }
    }

    std.mem.sort([]const u8, found.items, {}, struct {
        fn less(_: void, a: []const u8, c: []const u8) bool {
            return std.mem.lessThan(u8, a, c);
        }
    }.less);
    return found.items;
}
