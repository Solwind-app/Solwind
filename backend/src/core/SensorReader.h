#pragma once

#include "Paths.h"

#include <QString>

#include <atomic>

// Reads the sensors into lines of text (below), which Sensors::parse works on. Blocking file reads: meant for a worker
// thread (on some laptops a fan*_input read is an EC call of ~35 ms).
// Only reads; the one program it may start per round is nvidia-smi, and only when the card is awake.
// drmClients() below is the iGPU's part: looked for while somebody looks, apart from the rounds (it may hang).
namespace SensorReader {

struct Options {
    int smiTimeoutMs = 5000;   // nvidia-smi: SIGTERM after this (timeout -k 2 5) ...
    int smiKillMs = 2000;      // ... and SIGKILL this much later
    QString nvidiaSmi;         // "" = look it up in PATH (command -v nvidia-smi)
    const std::atomic<bool> *stop = nullptr;   // set: a running program is killed now (shutdown)
};

// One round:
//   name|label|millidegrees   for coretemp k10temp zenpower acpitz i915 xe amdgpu nouveau
//   name||asleep              an i915 / xe / amdgpu / nouveau card that sleeps: none of its files is read
//   fan|driver|number|rpm     every hwmon's fan*_input
//   nvidia||<millideg>|asleep|skip|fail   per NVIDIA display device (nvidia-smi only on gpu rounds, card awake)
//   usage|cpu|total|idle      /proc/stat's counters (added since sensors.sh; usage|gpu|percent next to a temperature)
QString round(const Paths &paths, bool gpu, const Options &opt = {});

// Who uses a graphics card, and how much: the DRM usage stats in /proc/<pid>/fdinfo (the kernel's
// Documentation/gpu/drm-usage-stats.rst) of i915, xe and amdgpu clients. Only this user's own processes can be read, so
// other users' clients are missing. A sleeping card: "" (reading an xe client's fdinfo wakes it).
//   drm|client|ns                            a client of the card (once, however often it is open), and when it was read
//                                            (CLOCK_MONOTONIC)
//   drm|client|engine|busy||capacity         i915, amdgpu: the engine's busy time, ns
//   drm|client|engine|busy|total|capacity    xe: busy and total cycles of the GPU's clock
// A read in /proc may hang: meant for a thread of its own. *stop ends the look between two processes or files ("" then).
QString drmClients(const Paths &paths, const QString &pciAddress, const std::atomic<bool> *stop = nullptr);

// hwinfo.sh (once):  cpu|model|threads   and   gpu|vendor|pci-address|model  per display device
QString hwInfo(const Paths &paths, const std::atomic<bool> *stop = nullptr);

} // namespace SensorReader
