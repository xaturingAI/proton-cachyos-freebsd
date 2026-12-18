# Fossilize on FreeBSD

Valve's [Fossilize](https://github.com/ValveSoftware/Fossilize) records the
Vulkan pipelines a game creates (`.foz` files) and replays them later, so the
GPU driver compiles them before the game starts instead of during loading.
Steam on Linux does this ("shader pre-caching"). Under the Linuxulator it
cannot help FreeBSD-native Wine: its replayer is a Linux binary and its
NVIDIA cache is keyed to the Linux driver build (PLAN.md items 30-32).

`freebsd.patch` (against `UPSTREAM_COMMIT`) makes Fossilize build and run
natively:

| Change | Why |
|---|---|
| `platform/futex_wrapper_freebsd.hpp` | futex lock via `_umtx_op(UMTX_OP_WAIT_UINT/WAKE)` (shared, cross-process) |
| `cli/fossilize_replay_freebsd.cpp` | child memory stats from `kinfo_proc` (no `/proc/<pid>/statm`) |
| `fossilize_replay_linux.hpp`, `fossilize_external_replayer_linux.hpp` | `procctl(PROC_PDEATHSIG_CTL)` instead of `prctl(PR_SET_PDEATHSIG)` |
| `path.cpp` | own executable path via `sysctl(KERN_PROC_PATHNAME)` (no `/proc/self/exe`); `st_mtim` |
| `fossilize_db.cpp` | `posix_fadvise` on FreeBSD too |
| `miniz/miniz.c` | no `stat64`/`fopen64` (FreeBSD `off_t` is 64-bit) |
| `cli/CMakeLists.txt` | link `libepoll-shim` (epoll, signalfd); use the system SPIR-V Tools if the submodule is absent |
| `fossilize_replay.cpp`, `fossilize_external_replayer.cpp` | accept `__FreeBSD__` |

## Build

Needs `cmake ninja libepoll-shim spirv-tools vulkan-loader` (packages).

    git clone https://github.com/ValveSoftware/Fossilize.git && cd Fossilize
    git checkout $(cat UPSTREAM_COMMIT)
    git submodule update --init rapidjson cli/volk cli/SPIRV-Headers cli/SPIRV-Cross
    git apply /path/to/freebsd.patch
    cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && ninja -C build

Outputs: `build/cli/fossilize-replay`, `build/cli/fossilize-list`,
`build/layer/libVkLayer_fossilize.so` + `VkLayer_fossilize.json`.

## Use (tested 2026-12-10, GTX 1060, nvidia 580.196.07)

Record (explicit layer; `FOSSILIZE=1` only works for implicit layers):

    VK_ADD_LAYER_PATH=<build>/layer VK_INSTANCE_LAYERS=VK_LAYER_fossilize \
    FOSSILIZE_DUMP_PATH=<dir>/<name> <vulkan program>

Replay into the same NVIDIA cache the game uses (proton-cachyos on FreeBSD
sets these per game, see `files/proton/patch-proton`):

    __GL_SHADER_DISK_CACHE_PATH=<shadercache>/nvidiav1 \
    __GL_SHADER_DISK_CACHE_APP_NAME=steamapp_shader_cache \
    __GL_SHADER_DISK_CACHE_SKIP_CLEANUP=1 \
    fossilize-replay --master-process --progress --num-threads 6 <file.foz>...

Verified: vkcube record -> replay -> `GLCache/54b8.../steamapp_shader_cache0.bin`
written by the FreeBSD driver. Robust (multi-process) mode, `--progress` and
child memory stats work.

## Known
- Single-process mode (no `--master-process`) hung once with 7 threads
  after skipping every pipeline (0.8 s CPU in 600 s). Use `--master-process`.
- Steam's downloaded `.foz` buckets are recorded on specific GPU classes. For
  Silent Hill f the NVIDIA bucket needs bindless UBOs (1,000,000 per set);
  a GTX 1060 allows 90, so only 37 of 11,894 pipelines apply. Recording our
  own runs is what helps older GPUs.
- Upstream candidate: everything here is `__FreeBSD__`-guarded.
