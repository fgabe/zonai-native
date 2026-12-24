"""Local NUP-to-native build workflow, run by the compiler window (gui.py) and by RecompLauncher (cli.py).

Both systems build with the bundle's own tools: Windows x64 with Python, llvm-mingw, deps and Ninja; Linux x86-64 with
Python, LLVM's clang and lld, the Steam Runtime sniper sysroot (glibc 2.31) in llvm/sysroot, deps (SDL3, Opus,
libvpx, zstd, Vulkan) and Ninja, so the player's PC needs no development packages (docs/hwaoi/linux.md)."""
from __future__ import annotations
import argparse
import contextlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import traceback
import time

SOURCE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SOURCE / "tools"))
from hwrecomp.nup import Nup, extract_exefs, safe_relative
from hwaoi_romfs import verified_application, verified_game
import hwaoi_aoc
import hwaoi
import hwaoi_icon
if str(SOURCE) not in sys.path:
    sys.path.insert(0, str(SOURCE))
from compiler import cache, host

STATE = "hwaoi-compiler.json"
# auto: the game takes its screen's size at each start (runtime/resolution.c) and the build leaves the setting alone
RESOLUTIONS = ("auto", "1280x720", "1920x1080", "2560x1440", "3840x2160")


def require(ok, message):
    if not ok:
        raise ValueError(message)


def save(path, value):
    pending = path.with_suffix(path.suffix + ".part")
    pending.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    pending.replace(path)


def bundle_check(bundle, *, defer_materialized=False):
    """Validate the bundle; build-only inputs may be hash-checked during synchronization."""
    bundle = Path(bundle).resolve(strict=True)
    manifest = json.loads((bundle / "bundle.json").read_text(encoding="utf-8"))
    require(manifest.get("format") == "hwaoi-compiler-v1", "Unsupported compiler bundle")
    for relative, expected in manifest["files"].items():
        path = (bundle / relative).resolve()
        require(path.is_relative_to(bundle) and path.is_file(), f"Missing bundle file: {relative}")
        critical_source = relative.startswith(("source/compiler/", "source/tools/hwrecomp/", "source/config/games/")) or relative in (
            "source/tools/hwaoi.py", "source/tools/hwaoi_romfs.py", "source/tools/hwaoi_aoc.py")
        deferred = defer_materialized and not critical_source and (relative.startswith(("source/", "llvm/", "deps/", "translator/")) or
                                           relative in (host.NINJA, *host.GAME_LIBS))
        if not deferred:
            require(hwaoi.sha256(path) == expected, f"Bundle file changed: {relative}. Extract the ZIP again.")
    for relative in host.required_files():
        require(relative in manifest["files"], f"Incomplete bundle: {relative}")
    return manifest


def nup_profile():
    profile = json.loads((SOURCE / "config/games/hwaoi-update-196608.json").read_text(encoding="utf-8"))
    return {**profile, "exefs_sha256": {**profile["modules"], "main.npdm": profile["npdm_sha256"]}}


def list_packages(archive, label):
    for package in archive.packages[:16]:
        kind = {0: "base", 1: "update", 2: "addon", 3: "addon_update", 4: "system"}[package.kind]
        print(f"  {label} package {package.index}: {kind}, title={package.title_id:016X}, "
              f"NCM={package.version}, standalone={bool(package.flags & 1)}", flush=True)


def identity_of(archive):
    return {"header": archive.header_sha256, "toc": archive.toc_sha256, "size": archive.file_size}


def inspect_nup(path, update=None):
    """Reject the wrong title/build or incomplete resources before extraction.

    update: an optional separate update NUP for a base-only game NUP; it becomes part of the build identity.
    """
    with Nup(path) as archive, (Nup(update) if update else contextlib.nullcontext()) as update_archive:
        list_packages(archive, "NUP")
        if update_archive is not None:
            require(update_archive.path != archive.path, "Select a different file as Update NUP, or leave it empty")
            list_packages(update_archive, "Update NUP")
        chosen, _, _ = verified_game(archive, nup_profile(), update_archive)
        addons = sum(p.kind in (2, 3) for a in (archive, update_archive) if a is not None for p in a.packages)
        if addons:
            print(f"  Found {addons} DLC/addon package(s); they are installed for the game after the base resources.",
                  flush=True)
        if update_archive is not None:
            print(f"  Using the base game with the update from the Update NUP (NCM {chosen[-1][1].version}); "
                  "its files are copied into the local resource cache.", flush=True)
        elif chosen[0][1].kind == 1:
            print("  No base record: using the standalone update with the complete verified game inventory.", flush=True)
        identity = identity_of(archive)
        if update_archive is not None:
            identity["update"] = identity_of(update_archive)
        return identity


def inspect_dlc_nup(path, game_paths):
    """A DLC NUP must hold at least one HWAoI add-on; it changes no game identity."""
    with Nup(path) as archive:
        require(all(archive.path != Path(p).resolve() for p in game_paths if p),
                "Select a different file as DLC NUP, or leave it empty")
        list_packages(archive, "DLC NUP")
        addons, _ = hwaoi_aoc.select_addons(archive, int(nup_profile()["title_id"], 16))
        require(bool(addons), "The DLC NUP contains no HWAoI DLC. Leave DLC NUP empty, or select the game's DLC dump.")
        print(f"  DLC NUP: {len(addons)} add-on(s) will be installed: " +
              ", ".join(f"{i} ({t:016X} v{v})" for i, (t, v, _) in addons.items()), flush=True)


def extract_game_exefs(nup, output, update=None):
    with Nup(nup) as archive, (Nup(update) if update else contextlib.nullcontext()) as update_archive:
        # Keep extraction on exactly the same selection as preflight and RomFS.
        if update_archive is None:
            packages, _, _ = verified_application(archive, nup_profile())
            return extract_exefs(archive, output, packages[0].index if len(packages) == 1 else None)
        _, exefs, _ = verified_game(archive, nup_profile(), update_archive)
        output = Path(output).resolve()
        require(not output.exists(), "output directory exists; choose a fresh directory")
        output.mkdir(parents=True)
        for name, (source, member) in exefs.items():
            target = output / safe_relative(name)
            require(target.resolve().is_relative_to(output), "extraction path escaped output directory")
            target.parent.mkdir(parents=True, exist_ok=True)
            with target.open("xb") as stream:
                stream.write(source.read_member(member))
        return {"output": str(output), "files": sorted(exefs)}


def install_game_dlc(nups, output):
    """Installs the HWAoI add-ons of each given NUP (game, update, DLC; later ones win) as work/game/aoc/<index> for
    runtime/aoc.c; unchanged installs are reused."""
    installed = {}
    for nup in ([nups] if isinstance(nups, (str, Path)) else nups):
        if nup:
            installed.update(hwaoi_aoc.install_from_nup(nup, Path(output) / "work/game/aoc",
                                                        int(nup_profile()["title_id"], 16),
                                                        log=lambda line: print(line, flush=True)))
    return installed


def fresh_output(output, bundle, nup, allow_lock=False, extra_nups=()):
    output, bundle, nup = Path(output).resolve(), Path(bundle).resolve(), Path(nup).resolve()
    require(not output.is_relative_to(bundle) and not bundle.is_relative_to(output),
            "Choose an output folder outside the extracted compiler folder")
    require(not nup.is_relative_to(output), "The output folder must not contain the source NUP")
    require(not any(Path(p).resolve().is_relative_to(output) for p in extra_nups if p),
            "The output folder must not contain the update or DLC NUP")
    require(not output.exists() or (output.is_dir() and all(allow_lock and p.name == ".hwaoi-compiler.lock"
            and p.is_file() and p.stat().st_size <= 1 for p in output.iterdir())),
            "Output folder is not empty. Choose a new empty folder; existing files are never overwritten.")
    parent = output
    while not parent.exists():
        parent = parent.parent
    require(shutil.disk_usage(parent).free >= 20 << 30, "At least 20 GiB free is required on the output drive")
    return output


def clean_environment(bundle):
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("HWAOI_", "DKB_", "TOTK_", "PYTHON"))}
    env["PYTHONUTF8"] = "1"
    env["PYTHONNOUSERSITE"] = "1"
    # No dependency on tools installed on the build author's PC or on the user's PATH.
    system = ((Path(os.environ.get("SystemRoot", "C:/Windows")) / "System32",) if host.WIN else
              (Path("/usr/bin"), Path("/bin")))
    env["PATH"] = os.pathsep.join(str(p) for p in (bundle / "llvm/bin", bundle / "bin", *system))
    return env


SHADER_LINES = ("gfx_shader: prepare", "gfx_shader: prepared", "preparation done", "prepare-shaders:")


def prepare_shaders(bundle, game):
    """Prepares, before the game starts, the shader variants it met in earlier play: hwaoi --prepare-shaders
    (runtime/vk_pipeline.c) translates each one into the build's shader cache and builds its stage library into the
    graphics driver's own disk cache, so the first start after a build, an update or a move does not do it while the
    player plays. The game records what it meets in shader-answers.bin and shader-programs.bin next to it, kept across
    builds; they are the seed (seed-*.bin, removed afterwards). A first build has none yet. A failure leaves the build
    as it is: the game then prepares them at its start, as before."""
    recorded = [(game / f"shader-{kind}.bin", game / f"seed-{kind}.bin") for kind in ("answers", "programs")]
    if not all(source.is_file() and source.stat().st_size > 16 for source, _ in recorded):
        print("  No shaders met in play yet: the game prepares each one when it first needs it.", flush=True)
        return
    translator = game / "xlate-managed-irbanks" / ("totk_xlate.exe" if host.WIN else "totk_xlate")
    env = clean_environment(bundle)
    env.update(HWAOI_GPU="vulkan", HWAOI_IR_BANKS="1", HWAOI_XLATE=str(translator))
    if host.WIN:
        env["HWAOI_ZLIB_DLL"] = str(game / "zlib1.dll")
    began = time.perf_counter()
    try:
        for source, seed in recorded:
            shutil.copyfile(source, seed)
        completed = subprocess.run([str(game / hwaoi.GAME_EXE), "--prepare-shaders"], cwd=game, env=env,
                                   stdin=subprocess.DEVNULL, capture_output=True, timeout=3600,
                                   creationflags=subprocess.CREATE_NO_WINDOW if host.WIN else 0)
        said = set()   # the runtime says some lines on both of its outputs
        for line in (completed.stdout + completed.stderr).decode("utf-8", "replace").splitlines():
            line = line.removeprefix("[host] ")
            if any(key in line for key in SHADER_LINES) and line not in said:
                said.add(line)
                print("  " + line[:240], flush=True)
        if completed.returncode:
            print(f"  The shaders could not be prepared now (exit code {completed.returncode}): the game prepares "
                  "them at its start.", flush=True)
        else:
            print(f"  Shaders met in play prepared in {time.perf_counter() - began:.1f}s.", flush=True)
    except (OSError, subprocess.SubprocessError) as error:
        print(f"  The shaders could not be prepared now ({error}): the game prepares them at its start.", flush=True)
    finally:
        for _, seed in recorded:
            with contextlib.suppress(OSError):
                seed.unlink()


def run_tool(bundle, output, *arguments):
    command = [str(bundle / host.PYTHON), "-E", "-s", "-X", "utf8", str(output / "tools/hwaoi.py"), *map(str, arguments)]
    print("+ " + subprocess.list2cmdline(command), flush=True)
    process = subprocess.Popen(command, cwd=output, env=clean_environment(bundle), stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace")
    for line in process.stdout:
        print(line, end="", flush=True)
    process.stdout.close()
    code = process.wait()
    require(code == 0, f"Build step failed (exit {code}). See compiler.log for details.")


class Tee:
    def __init__(self, stream, log):
        self.stream, self.log = stream, log
    def write(self, value):
        if self.stream:
            try:
                self.stream.write(value)
            except UnicodeEncodeError:
                # Dump names often use U+A789 for ':'; a cp1252 console cannot show it. compiler.log keeps
                # the exact text, the console gets a replacement character instead of a failed build.
                encoding = getattr(self.stream, "encoding", None) or "ascii"
                self.stream.write(value.encode(encoding, "replace").decode(encoding))
            self.stream.flush()
        self.log.write(value)
        self.log.flush()
    def flush(self):
        self.log.flush()


def build(bundle, nup, output, jobs=0, resolution="auto", unlock=False, update_nup=None, dlc_nup=None):
    started = time.perf_counter()
    require(host.SUPPORTED, "Windows x64 or Linux x86-64 is required")
    require(0 <= jobs <= 8 and resolution in RESOLUTIONS, "Invalid build settings")
    bundle = Path(bundle).resolve(strict=True)
    nup = Path(nup).resolve(strict=True)
    update_nup = Path(update_nup).resolve(strict=True) if update_nup else None
    dlc_nup = Path(dlc_nup).resolve(strict=True) if dlc_nup else None
    print("[1/6] Checking compiler files and game identity...", flush=True)
    manifest = bundle_check(bundle, defer_materialized=True)
    checked = time.perf_counter()
    print(f"  Bundle preflight: {checked - started:.2f}s; managed inputs verified before use.", flush=True)
    identity = inspect_nup(nup, update_nup)
    if dlc_nup:
        inspect_dlc_nup(dlc_nup, (nup, update_nup))
    before = nup.stat()
    output = Path(output).resolve()
    marker = output / STATE
    existing = json.loads(marker.read_text(encoding="utf-8")) if marker.is_file() else None
    if existing is None:
        output = fresh_output(output, bundle, nup, allow_lock=True, extra_nups=(update_nup, dlc_nup))
    else:
        # The same copy (identity: header, TOC, size, update) may have moved since the last build: the state and the
        # resource cache then follow it (the cache is made again from the new place).
        require(isinstance(existing, dict) and existing.get("format") == "hwaoi-local-build-v1" and existing.get("nup_identity") == identity,
                "This output belongs to a different source NUP or update NUP. Choose a new output folder.")
        if Path(existing.get("nup", "")).resolve() != nup:
            print(f"  The source NUP moved since the last build: now {nup}", flush=True)
        require(not output.is_relative_to(bundle) and not bundle.is_relative_to(output) and not nup.is_relative_to(output),
                "Choose an output folder outside the compiler and source NUP")
        require(shutil.disk_usage(output).free >= 2 << 30, "Updating needs at least 2 GiB free")
    output.mkdir(parents=True, exist_ok=True)
    with cache.workspace_lock(output):
        # Recheck after acquiring the lock, before replacing managed source files.
        if marker.is_file():
            current = json.loads(marker.read_text(encoding="utf-8"))
            require(current.get("nup_identity") == identity and current.get("format") == "hwaoi-local-build-v1",
                    "Output identity changed while waiting for its lock")
            existing = current
        else:
            require(all(p.name == ".hwaoi-compiler.lock" for p in output.iterdir()), "Unmarked output folder is not empty")
        game = output / "work/build/hwaoi196608"
        for name in (host.GAME_EXE, *hwaoi.LEGACY_EXES):
            if (game / name).is_file():
                try:
                    with (game / name).open("r+b"):
                        pass
                except OSError as error:
                    raise ValueError("Close the compiled game before updating this output folder") from error
        state = dict(existing or {})
        state.update(format="hwaoi-local-build-v1", status="incomplete", source_revision=manifest["source_revision"],
                     aod_prepare_version=manifest.get("aod_prepare_version"),
                     nup=str(nup), nup_identity=identity, resolution=resolution, rate_unlock=bool(unlock),
                     update_nup=str(update_nup) if update_nup else None, dlc_nup=str(dlc_nup) if dlc_nup else None)
        save(marker, state)
        backup = Path("work/backups") / f"compiler-{time.time_ns()}"
        sources = {p: sha for p, sha in manifest["files"].items() if p.startswith("source/")}
        syncing = time.perf_counter()
        cache.synchronize(bundle, output, sources, lambda p: Path(p).relative_to("source"), backup, state.get("source_files"))
        state["source_files"] = sources
        toolchain_stamp = cache.prepare_tools(bundle, output, manifest, backup)
        print(f"  Source/tool synchronization: {time.perf_counter() - syncing:.2f}s", flush=True)
        state["setup_timings"] = {"preflight": round(checked - started, 3),
                                  "source_tools": round(time.perf_counter() - syncing, 3)}
        save(marker, state)
        with (output / "compiler.log").open("a", encoding="utf-8") as log, contextlib.redirect_stdout(Tee(sys.stdout, log)):
            return build_stages(bundle, nup, output, jobs, resolution, unlock, state, manifest, before, toolchain_stamp, started)


def build_stages(bundle, nup, output, jobs, resolution, unlock, state, manifest, before, toolchain_stamp, total_started):
    started = time.perf_counter()
    timings = dict(state.get("setup_timings", {}))
    def done(stage, began):
        timings[stage] = round(time.perf_counter() - began, 3)
        state["timings"] = timings
        save(output / STATE, state)
        print(f"  {stage}: {timings[stage]:.2f}s", flush=True)
    try:
        exefs = output / "work/game/exefs"
        print("[2/6] Extracting and hashing executable modules...", flush=True)
        began = time.perf_counter()
        try:
            verified = hwaoi.verify(exefs)
            print("  Reusing verified executable modules.", flush=True)
        except (OSError, ValueError):
            cache.quarantine(output, exefs)
            extract_game_exefs(nup, exefs, state.get("update_nup"))
            verified = hwaoi.verify(exefs)
        done("exefs", began)
        print("[3/6] Preparing the read-only game resource cache...", flush=True)
        began = time.perf_counter()
        common = ["--exefs", exefs]
        romfs = output / "work/game/romfs"
        resource = cache.resource_cache(romfs, state["nup_identity"], verified["exefs_sha256"], nup, state.get("resource_cache"))
        if resource is None:
            cache.quarantine(output, romfs)
            run_tool(bundle, output, *common, "prepare-romfs", "--nup", nup,
                     *(["--update-nup", state["update_nup"]] if state.get("update_nup") else []))
            resource = cache.resource_cache(romfs, state["nup_identity"], verified["exefs_sha256"], nup, None, prepared=True)
            require(resource is not None, "Prepared resource cache failed validation")
        else:
            print("  Reusing verified resource cache.", flush=True)
        state["resource_cache"] = resource
        done("resources", began)
        print("[3/6] Installing DLC (add-on content)...", flush=True)
        began = time.perf_counter()
        installed = install_game_dlc([nup, state.get("update_nup"), state.get("dlc_nup")], output)
        state["dlc"] = sorted(installed)
        done("dlc", began)
        print("[4/6] Translating ARM64 game code to C...", flush=True)
        began = time.perf_counter()
        generated = output / "work/generated/hwaoi196608-full"
        generation_key = cache.generation_key(output, manifest, unlock)
        reuse = state.get("generation_key") == generation_key and state.get("generated_files")
        try:
            hwaoi.require_successful_generation(generated)
            reuse = reuse and cache.generated_files(generated) == state["generated_files"]
        except (OSError, ValueError):
            reuse = False
        if reuse:
            print("  Reusing verified generated C; generator and profile unchanged.", flush=True)
        else:
            if generated.exists() and not (generated / "hwaoi-input.json").is_file():
                cache.quarantine(output, generated)
            run_tool(bundle, output, *common, "generate", "--rate-unlock" if unlock else "--display-settings",
                     "--out", "work/generated/hwaoi196608-full", "--limit", "0", "--jobs", jobs)
            state["generation_key"] = generation_key
            state["generated_files"] = cache.generated_files(generated)
        done("generation", began)
        print(f"[5/6] Compiling and linking the native {host.HOST_NAME} game (this can take a while)...", flush=True)
        began = time.perf_counter()
        icon = output / "work/game/icon.ico"   # the cover from the user's own NUP; never shipped with the source
        has_icon = False
        if host.WIN:   # an icon resource of the executable; a Linux executable has none
            try:
                has_icon = hwaoi_icon.write_icon(nup, icon, state.get("update_nup"))
            except (OSError, ValueError, subprocess.SubprocessError) as error:
                print(f"  The game icon could not be prepared ({error}); building without it.", flush=True)
        if not has_icon and icon.is_file():
            icon.unlink()
        run_tool(bundle, output, *common, "build", "--romfs", "work/game/romfs", "--deps", output / "work/toolchain/deps",
                 "--toolchain", output / "work/toolchain/llvm", "--ninja", output / "work/toolchain" / host.NINJA_INSTALLED,
                 *(["--sysroot", output / "work/toolchain" / host.SYSROOT] if host.SYSROOT else []),
                 "--toolchain-stamp", toolchain_stamp, "--jobs", jobs, *(["--icon", icon] if has_icon and host.WIN else []))
        game = output / "work/build/hwaoi196608"
        require((game / host.GAME_EXE).is_file(), "The linker did not produce the game executable")
        for name in hwaoi.LEGACY_EXES:   # executables of earlier names; free their space
            if (game / name).is_file():
                (game / name).unlink()
        done("compile_link", began)
        print("[6/6] Installing the shader translator and launch settings, preparing shaders...", flush=True)
        game = output / "work/build/hwaoi196608"
        delivery = {p: sha for p, sha in manifest["files"].items() if p.startswith("translator/") or p in host.GAME_LIBS}
        def destination(relative):
            return Path("work/build/hwaoi196608") / (Path(relative).name if relative in host.GAME_LIBS else
                Path("xlate-managed-irbanks") / Path(relative).relative_to("translator"))
        cache.synchronize(bundle, output, delivery, destination, Path("work/backups") / f"delivery-{time.time_ns()}",
                          state.get("delivery_files"))
        state["delivery_files"] = delivery
        if not host.WIN:
            for relative in delivery:   # the copies keep the bundle's modes, but a repaired file may not
                path = output / destination(relative)
                if relative == host.TRANSLATOR or relative.startswith("bin/"):
                    path.chmod(0o755)
            write_launcher(output, game, unlock)
        if not (game / "hwaoi.ini").is_file():
            asked = "" if resolution == "auto" else "output_res=" + resolution + "\n"
            (game / "hwaoi.ini").write_text("[settings]\n" + asked + "render_scale=100\nfps_limit=60\n", encoding="utf-8")
        elif resolution != "auto":   # a size asked for with this build; otherwise the player's own setting stays
            lines = (game / "hwaoi.ini").read_text(encoding="utf-8").splitlines(keepends=True)
            found = False
            for i, line in enumerate(lines):
                if line.split("=", 1)[0].strip().lower() == "output_res" and "=" in line:
                    found = True
                    if line.split("=", 1)[1].strip() != resolution:
                        lines[i] = f"output_res={resolution}\n"
            if not found:
                lines.append(f"\n[display]\noutput_res={resolution}\n")
            cache.write_changed(game / "hwaoi.ini", "".join(lines).encode("utf-8"))
        prepare_shaders(bundle, game)
        after = nup.stat()
        require((before.st_size, before.st_mtime_ns) == (after.st_size, after.st_mtime_ns), "Source NUP changed during build")
        state.update(status="complete", executable_sha256=hwaoi.sha256(game / host.GAME_EXE))
        state["timings"]["stages_total"] = round(time.perf_counter() - started, 3)
        state["timings"]["total"] = round(time.perf_counter() - total_started, 3)
        save(output / STATE, state)
        if not host.WIN:
            print(f"  To start the game without the compiler, run: {output / host.LAUNCHER_SCRIPT}", flush=True)
        print("BUILD COMPLETE. Use Open compiled game in the compiler window.\n"
              "Keep the NUP at its original location: the game reads resources from it.\n"
              "This local output contains game-derived files and is not for redistribution.", flush=True)
    except Exception:
        traceback.print_exc(file=sys.stdout)
        raise
    return output


def launch(bundle, output):
    bundle, output = Path(bundle).resolve(strict=True), Path(output).resolve(strict=True)
    bundle_check(bundle)
    state = json.loads((output / STATE).read_text(encoding="utf-8"))
    require(state.get("format") == "hwaoi-local-build-v1" and state.get("status") == "complete", "Build is incomplete")
    require(inspect_nup(state["nup"], state.get("update_nup")) == state["nup_identity"],
            "Source NUP or update NUP has moved or changed")
    game = output / "work/build/hwaoi196608" / host.GAME_EXE
    if not host.WIN:
        require(game.is_file(), "The compiled game is missing; click Compile / update")
        require(hwaoi.sha256(game) == state["executable_sha256"], "Compiled executable has changed; rebuild in a fresh folder")
        script = output / host.LAUNCHER_SCRIPT
        if not script.is_file():
            write_launcher(output, game.parent, state["rate_unlock"])
        log = output / "work/logs"
        log.mkdir(parents=True, exist_ok=True)
        # The game outlives the compiler window: its own session, output to the launcher's log only.
        subprocess.Popen([str(script)], cwd=output, env={k: v for k, v in os.environ.items() if not k.startswith(("PYTHON", "APP", "TCL_", "TK_"))},
                         stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
        print(f"Game started. Its log is in {log}", flush=True)
        return
    if not game.is_file():   # compiled before the executable was renamed
        game = next((game.with_name(n) for n in hwaoi.LEGACY_EXES if game.with_name(n).is_file()), game)
    require(game.is_file(), "The compiled game is missing; click Compile / update")
    require(hwaoi.sha256(game) == state["executable_sha256"], "Compiled executable has changed; rebuild in a fresh folder")
    env = clean_environment(bundle)
    env["HWAOI_RATE_UNLOCK"] = "1" if state["rate_unlock"] else "0"
    command = [str(bundle / host.PYTHON), "-E", "-s", str(output / "tools/hwaoi.py"), "launch",
               "--exe", str(game), "--zlib", str(game.parent / "zlib1.dll"), "--no-captures"]
    completed = subprocess.run(command, cwd=output, env=env)
    require(completed.returncode == 0, "Game launch failed; see the launch report under work/reports")


LAUNCHER = """#!/bin/sh
# Starts Zonai Native (Hyrule Warriors: Age of Imprisonment) as compiled by its compiler. Written by the compiler;
# rewritten on every Compile / update. Add it to Steam as a non-Steam game, or run it from a terminal.
# Variables already set in the environment win (for example SDL_VIDEODRIVER=wayland).
OUT="$(cd "$(dirname "$0")" && pwd)"
GAME="$OUT/work/build/hwaoi196608"
mkdir -p "$OUT/work/saves/hwaoi196608" "$OUT/work/logs"
export HWAOI_GPU=vulkan HWAOI_INPUT="${{HWAOI_INPUT:-auto}}" HWAOI_RUMBLE=0 HWAOI_PROGRESS=1
export HWAOI_EXEFS="$OUT/work/game/exefs" HWAOI_PROFILE_DIR="$OUT/work/saves/hwaoi196608"
export HWAOI_GSV_LOCAL_FRAME_POLICY=1 HWAOI_NATIVE_INFLATE=1 HWAOI_ZLIB_DLL="$GAME/{zlib}"
export HWAOI_POOL_BACKPRESSURE=1 HWAOI_POOL_DIAG=0 HWAOI_CORE_STALL_DIAG=0
export HWAOI_IR_BANKS=1 HWAOI_XLATE="$GAME/xlate-managed-irbanks/totk_xlate"
export HWAOI_PIPE_SYNC=0 HWAOI_PIPE_SKIP=strict HWAOI_PIPE_PREBUILD=1 HWAOI_RATE_UNLOCK={unlock}
# XWayland by default: on NVIDIA with native Wayland, resizing from the menu could end the game.
export SDL_VIDEODRIVER="${{SDL_VIDEODRIVER:-x11}}"
cd "$GAME" && exec "./{exe}" --play-experimental "$@" > "$OUT/work/logs/play-$(date +%Y%m%d-%H%M%S).log" 2>&1
"""


def write_launcher(output, game, unlock):
    """Linux: the start script in the output folder (the settings tools/linux/play.sh uses)."""
    script = output / host.LAUNCHER_SCRIPT
    cache.write_changed(script, LAUNCHER.format(zlib=host.ZLIB, exe=host.GAME_EXE, unlock="1" if unlock else "0").encode("utf-8"))
    script.chmod(0o755)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("build", "launch", "check"))
    parser.add_argument("--bundle", type=Path, required=True)
    parser.add_argument("--nup", type=Path)
    parser.add_argument("--update-nup", type=Path, help="optional separate update NUP for a base-only game NUP")
    parser.add_argument("--dlc-nup", type=Path, help="optional NUP holding the game's DLC")
    parser.add_argument("--output", type=Path)
    parser.add_argument("--jobs", type=int, default=0)
    parser.add_argument("--resolution", choices=RESOLUTIONS, default="auto")
    parser.add_argument("--unlock", action="store_true")
    args = parser.parse_args()
    try:
        if args.action == "check":
            bundle_check(args.bundle)
            if args.nup:
                print(json.dumps(inspect_nup(args.nup)))
            print("Compiler bundle checks passed")
        elif args.action == "build":
            require(args.nup and args.output, "Choose a game NUP and output folder")
            build(args.bundle, args.nup, args.output, args.jobs, args.resolution, args.unlock,
                  args.update_nup, args.dlc_nup)
        else:
            require(args.output, "Choose the completed output folder")
            launch(args.bundle, args.output)
        return 0
    except Exception as error:
        print(f"ERROR: {error}", file=sys.stderr, flush=True)
        return 2


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")
    raise SystemExit(main())
