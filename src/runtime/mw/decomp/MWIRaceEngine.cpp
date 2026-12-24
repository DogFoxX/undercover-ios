// From UndercoverMWPhysics by gaycoderprincess (../README.md), changed for this port. Mozilla Public License 2.0 (../LICENSE).
namespace MWIRaceEngine {
	EngineRacer* GetEngineRacer(uintptr_t ptr) {
		return (EngineRacer*)ptr;
	}

	float GetPerfectLaunchRange(uintptr_t ptr, float* range) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetPerfectLaunchRange(*range);
	}
}
