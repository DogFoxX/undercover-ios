// From UndercoverMWPhysics by gaycoderprincess (../README.md), changed for this port. Mozilla Public License 2.0 (../LICENSE).
namespace MWIChassis {
	// this is horrible but vtables don't work with the way i have this set up
	ChassisMW* GetChassis(uintptr_t ptr) {
		return (ChassisMW*)ptr;
	}

	bool IsChassisSimple(uintptr_t ptr) {
		return GetChassis(ptr)->mSimple;
	}

	SuspensionSimpleMW* GetSuspensionSimple(uintptr_t ptr) {
		return (SuspensionSimpleMW*)ptr;
	}

	SuspensionRacerMW* GetSuspensionRacer(uintptr_t ptr) {
		return (SuspensionRacerMW*)ptr;
	}

	float GetWheelTraction(uintptr_t ptr, unsigned int index) {
		if (IsChassisSimple(ptr)) {
			return GetSuspensionSimple(ptr)->mTires[index]->mTraction;
		}
		else {
			return GetSuspensionRacer(ptr)->GetWheelTraction(index);
		}
	}
	float GetWheelSlipRatio(uintptr_t ptr, unsigned int index) { // todo this is weird
		float traction = 1.0;
		if (IsChassisSimple(ptr)) {
			traction = GetSuspensionSimple(ptr)->mTires[index]->mTraction;
		}
		else {
			traction = GetSuspensionRacer(ptr)->GetWheelTraction(index);
		}
		traction *= 1.25; // a bit of leeway so turning doesn't immediately make skidmarks
		return UMath::Clamp(1.0f - traction, 0.0f, 1.0f);
	}
	float GetDragBoost(uintptr_t ptr) {
		return 0.0;
	}
	unsigned int GetNumWheels(uintptr_t ptr) {
		return 4;
	}
	UMath::Vector3 *GetWheelCenterPos(uintptr_t ptr, UMath::Vector3 *result, unsigned int i) {
		if (IsChassisSimple(ptr)) {
			return GetSuspensionSimple(ptr)->GetWheelCenterPos(result, i);
		}
		else {
			return GetSuspensionRacer(ptr)->GetWheelCenterPos(result, i);
		}
	}
	float GetWheelTorque(uintptr_t ptr, unsigned int i) {
		if (IsChassisSimple(ptr)) {
			return GetSuspensionSimple(ptr)->mTires[i]->mAppliedTorque;
		}
		else {
			return GetSuspensionRacer(ptr)->GetWheelTorque(i);
		}
	}
	float GetWheelBrakeTorque(uintptr_t ptr, unsigned int i) {
		if (IsChassisSimple(ptr)) {
			return 0.0;
		}
		else {
			return GetSuspensionRacer(ptr)->GetWheelBrakeTorque(i);
		}
	}
	float GetWheelLoad(uintptr_t ptr, unsigned int i) {
		if (IsChassisSimple(ptr)) {
			return GetSuspensionSimple(ptr)->mTires[i]->mLoad;
		}
		else {
			return GetSuspensionRacer(ptr)->GetWheelLoad(i);
		}
	}
	bool IsWheelOnGround(uintptr_t ptr, unsigned int i) {
		if (IsChassisSimple(ptr)) {
			return GetSuspensionSimple(ptr)->mTires[i]->IsOnGround();
		}
		else {
			return GetSuspensionRacer(ptr)->IsWheelOnGround(i);
		}
	}
	float GetSuspensionMaxTravel(uintptr_t ptr, unsigned int i) { // todo is this correct
		auto pThis = GetChassis(ptr);
		return INCH2METERS(pThis->mMWAttributes->TRAVEL.At(IsRear(i)));
	}
	float GetCompression(uintptr_t ptr, unsigned int i) {
		if (IsChassisSimple(ptr)) {
			return GetSuspensionSimple(ptr)->mTires[i]->GetCompression();
		}
		else {
			return GetSuspensionRacer(ptr)->GetCompression(i);
		}
	}
	float GuessCompression(uintptr_t ptr, unsigned int id, float downforce) {
		auto pThis = GetChassis(ptr);
		float compression = 0.0f;
		if (downforce < 0.0f) {
			unsigned int axle = id / 2;
			float spring_weight = LBIN2NM(pThis->mMWAttributes->SPRING_STIFFNESS.At(axle));
			downforce *= 0.25f;
			compression = -downforce / spring_weight;
		}
		return compression;
	}
	void ForceCompression(uintptr_t ptr, unsigned int id, float f) { // todo does this break stuff due to uc using it
		if (IsChassisSimple(ptr)) {
			return GetSuspensionSimple(ptr)->mTires[id]->SetCompression(f);
		}
		else {
			return GetSuspensionRacer(ptr)->ForceCompression(id, f);
		}
	}
	void DecompressShocks(uintptr_t ptr) {
	}
	float GetWheelSlip(uintptr_t ptr, unsigned int id) {
		if (IsChassisSimple(ptr)) {
			return GetSuspensionSimple(ptr)->mTires[id]->mSlip;
		}
		else {
			return GetSuspensionRacer(ptr)->GetWheelSlip(id);
		}
	}
	float GetToleratedSlip(uintptr_t ptr, unsigned int id) {
		if (IsChassisSimple(ptr)) {
			return GetSuspensionSimple(ptr)->mTires[id]->mMaxSlip;
		}
		else {
			return GetSuspensionRacer(ptr)->GetToleratedSlip(id);
		}
	}
	float GetWheelSkid(uintptr_t ptr, unsigned int id) {
		if (IsChassisSimple(ptr)) {
			return GetSuspensionSimple(ptr)->mTires[id]->mLateralSpeed;
		}
		else {
			return GetSuspensionRacer(ptr)->GetWheelSkid(id);
		}
	}
	float GetWheelSlipAngle(uintptr_t ptr, unsigned int id) {
		if (IsChassisSimple(ptr)) {
			return GetSuspensionSimple(ptr)->mTires[id]->mSlipAngle;
		}
		else {
			return GetSuspensionRacer(ptr)->GetWheelSlipAngle(id);
		}
	}
	int GetNumWheelsOnGround(uintptr_t ptr) {
		if (IsChassisSimple(ptr)) {
			return GetSuspensionSimple(ptr)->mNumWheelsOnGround;
		}
		else {
			return GetSuspensionRacer(ptr)->GetNumWheelsOnGround();
		}
	}
	unsigned int GetNumWheelsOnBand(uintptr_t ptr) { // todo what is this?
		return 0;
	}
	float GetWheelAngularVelocity(uintptr_t ptr, int index) {
		if (IsChassisSimple(ptr)) {
			return GetSuspensionSimple(ptr)->mTires[index]->mAV;
		}
		else {
			return GetSuspensionRacer(ptr)->GetWheelAngularVelocity(index);
		}
	}
	void SetWheelAngularVelocity(uintptr_t ptr, int i, float f) {
		if (IsChassisSimple(ptr)) {
			GetSuspensionSimple(ptr)->mTires[i]->mAV = f;
		}
		else {
			GetSuspensionRacer(ptr)->SetWheelAngularVelocity(i, f);
		}
	}
	void SetWheelMaxAngularVelocity(uintptr_t ptr, int i, float f) { // todo this doesn't exist
	}
	float GetWheelSteer(uintptr_t ptr, unsigned int wheel) {
		if (IsChassisSimple(ptr)) {
			return wheel < 2 ? RAD2ANGLE(GetSuspensionSimple(ptr)->mWheelSteer[wheel]) : 0.0f;
		}
		else {
			return GetSuspensionRacer(ptr)->GetWheelSteer(wheel);
		}
	}
	bool CalculateFFBSteeringState(uintptr_t ptr, uint32_t) {
		return false;
	}
	float GetSuspensionDigression(uintptr_t ptr, unsigned int i) { // todo is this correct
		auto pThis = GetChassis(ptr);
		return 1.0f - pThis->mMWAttributes->SHOCK_DIGRESSION.At(IsRear(i));
	}
	float GetWheelLateralForce(uintptr_t ptr, unsigned int i) {
		if (IsChassisSimple(ptr)) {
			return GetSuspensionSimple(ptr)->mTires[i]->mLateralForce;
		}
		else {
			return GetSuspensionRacer(ptr)->GetWheelLateralForce(i);
		}
	}
	float GetRideHeight(uintptr_t ptr, unsigned int idx) {
		auto pThis = GetChassis(ptr);
		float ride = pThis->GetRideHeight(idx);
		const Physics::Tunings *tunings = GetVehicleMWTunings(pThis->GetVehicle());
		if (tunings) {
			ride += INCH2METERS(tunings->Value[Physics::Tunings::RIDEHEIGHT]);
		}
		return ride;
	}
	float GetWheelRadius(uintptr_t ptr, unsigned int idx) {
		if (IsChassisSimple(ptr)) {
			return GetSuspensionSimple(ptr)->mTires[idx]->mRadius;
		}
		else {
			return GetSuspensionRacer(ptr)->GetWheelRadius(idx);
		}
	}
	float GetMaxSteering(uintptr_t ptr) {
		if (IsChassisSimple(ptr)) {
			return 45.0;
		}
		else {
			return GetSuspensionRacer(ptr)->GetMaxSteering();
		}
	}
	void MatchSpeed(uintptr_t ptr, float speed, bool for_nis) {
		if (IsChassisSimple(ptr)) {
			return GetSuspensionSimple(ptr)->MatchSpeed(speed);
		}
		else {
			return GetSuspensionRacer(ptr)->MatchSpeed(speed);
		}
	}
	float GetDriveshaftTorqueEffect(uintptr_t ptr) {
		return 0.0;
	}
	float GetRenderMotion(uintptr_t ptr) {
		auto pThis = GetChassis(ptr);
		return pThis->mMWAttributes->RENDER_MOTION;
	}
	ISteeringWheel::SteeringType GetSteeringType(uintptr_t ptr) {
		auto pThis = GetChassis(ptr);

		ISteeringWheel::SteeringType steer_type = ISteeringWheel::kGamePad;

		IPlayer *player = pThis->GetOwner()->GetPlayer();
		if (player) {
			ISteeringWheel *device = player->GetSteeringDevice();

			if (device && device->IsConnected()) {
				steer_type = device->GetSteeringType();
			}
		}

		return steer_type;
	}
	float GetWheelTorqueRatio(uintptr_t ptr, unsigned int i) { // todo what is this
		if (IsChassisSimple(ptr)) {
			return GetSuspensionSimple(ptr)->GetWheelTorqueRatio(i);
		}
		else {
			return GetSuspensionRacer(ptr)->GetWheelTorqueRatio(i);
		}
	}
	float GetWheelIdealTorque(uintptr_t ptr, unsigned int i) { // todo what is this
		if (IsChassisSimple(ptr)) {
			auto pThis = GetSuspensionSimple(ptr);
			return std::min(pThis->mTires[i]->mAppliedTorque / pThis->mTires[i]->mRadius, 0.0f);
		}
		else {
			auto pThis = GetSuspensionRacer(ptr);
			return std::min(pThis->GetWheelTorque(i) / pThis->GetWheelRadius(i), 0.0f);
		}
	}
	void SetWheelRemoved(uintptr_t ptr, unsigned int i, bool b) { // todo
	}
	void SetWheelMaximumTorqueRatio(uintptr_t ptr, unsigned int i, float f) { // todo
	}
	bool IsAntiBrakeLockOn(uintptr_t ptr) { return false; }
	int GetAntiBrakeLockLevel(uintptr_t ptr) { return 0; }
	void SetAntiBrakeLockLevel(uintptr_t ptr, int i) { return; }
	bool IsStabilityManagementOn(uintptr_t ptr) { return false; }
	int GetStabilityManagementLevel(uintptr_t ptr) { return 0; }
	void SetStabilityManagementLevel(uintptr_t ptr, int i) { return; }
	bool IsDriftAsssistOn(uintptr_t ptr) { return false; }
	int GetDriftAssistLevel(uintptr_t ptr) { return 0; }
	void SetDriftAssistLevel(uintptr_t ptr, int i) { return; }
	bool IsDriftGlueToRoadOn(uintptr_t ptr) { return false; }
	int GetDriftGlueToRoadLevel(uintptr_t ptr) { return 0; }
	void SetDriftGlueToRoadLevel(uintptr_t ptr, int i) { return; }
	bool IsDriftDynamicBrakeOn(uintptr_t ptr) { return false; }
	int GetDriftDynamicBrakeLevel(uintptr_t ptr) { return 0; }
	void SetDriftDynamicBrakeLevel(uintptr_t ptr, int i) { return; }
	bool IsDriftSpeedControlOn(uintptr_t ptr) { return false; }
	int GetDriftSpeedControlLevel(uintptr_t ptr) { return 0; }
	void SetDriftSpeedControlLevel(uintptr_t ptr, int i) { return; }
	bool IsRacelineAssistOn(uintptr_t ptr) { return false; }
	int GetRacelineAssistLevel(uintptr_t ptr) { return 0; }
	void SetRacelineAssistLevel(uintptr_t ptr, int i) { return; }
	bool IsBrakingAssistOn(uintptr_t ptr) { return false; }
	int GetBrakingAssistLevel(uintptr_t ptr) { return 0; }
	void SetBrakingAssistLevel(uintptr_t ptr, int i) { return; }
	float GetDragCoefficient(uintptr_t ptr) {
		auto pThis = GetChassis(ptr);
		return pThis->mMWAttributes->DRAG_COEFFICIENT;
	}
	float GetDownCoefficient(uintptr_t ptr) {
		auto pThis = GetChassis(ptr);
		return pThis->mMWAttributes->AERO_COEFFICIENT;
	}
	float GetStaticGripForSpeed(uintptr_t ptr, float f) { // todo
		return 0.8;
	}
	void SetClutchKickExtraTireSpin(uintptr_t ptr, float f) { // todo
	}
	float GetWheelieAngle(uintptr_t ptr) { // todo
		return 0.0;
	}
	bool IsStaticResetCondition(uintptr_t ptr) {
		return false;
	}
	void SetAICatchOverride(uintptr_t ptr, bool) {
	}
	float GetSlipToGripImpactTime(uintptr_t ptr) { // todo
		return 0.0;
	}
	float GetJumpTime(uintptr_t ptr) {
		auto pThis = GetChassis(ptr);
		return pThis->mJumpTime;
	}
	float GetTimeFromLanding(uintptr_t ptr) { // todo
		return 0.0;
	}
	bool IsCounterSteering(uintptr_t ptr) { // todo
		return false;
	}
}
