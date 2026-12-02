// Ask laptop graphics drivers to run compAInion on the dedicated GPU instead of the integrated one.
// NVIDIA Optimus and AMD switchable graphics look for these exported symbols in the executable.
// Without them, Windows may pick the integrated GPU (seen in practice: Intel Iris Xe instead of an RTX).
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
