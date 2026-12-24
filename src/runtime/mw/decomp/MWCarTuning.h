// From UndercoverMWPhysics by gaycoderprincess (../README.md), changed for this port. Mozilla Public License 2.0 (../LICENSE).
enum eReformedTuning {
	REFORMED_TURBO_BOOST_CONTROLLER = 0, // -1.0 low rpms 1.0 high rpms
	REFORMED_GEAR_RATIO_FINAL = 1, // -1.0 higher 1.0 lower
	REFORMED_STEERING_SPEED = 2, // -1.0 slower 1.0 faster
	REFORMED_HANDBRAKE_PRESSURE = 3, // -1.0 low 1.0 high
	REFORMED_SWAYBAR_STIFFNESS = 4, // -1.0 softer 1.0 stiffer
};

struct MWCarTuning {
	std::string carName;

	// chassis
	AxlePair SHOCK_DIGRESSION;
	AxlePair SPRING_PROGRESSION;
	AxlePair TRAVEL;
	AxlePair RIDE_HEIGHT;
	AxlePair SHOCK_EXT_STIFFNESS;
	AxlePair SHOCK_STIFFNESS;
	AxlePair SPRING_STIFFNESS;
	AxlePair SHOCK_VALVING;
	AxlePair SWAYBAR_STIFFNESS;
	float ROLL_CENTER;
	float SHOCK_BLOWOUT;
	float AERO_CG;
	float RENDER_MOTION;
	float AERO_COEFFICIENT;
	float FRONT_WEIGHT_BIAS;
	float DRAG_COEFFICIENT;

	// brakes
	AxlePair BRAKE_LOCK;
	AxlePair BRAKES;
	float EBRAKE;

	// tires
	std::vector<float> YAW_CONTROL;
	AxlePair GRIP_SCALE;
	AxlePair DYNAMIC_GRIP;
	AxlePair STATIC_GRIP;
	float STEERING;
	float YAW_SPEED;

	// transmission
	std::vector<float> GEAR_RATIO;
	float DIFFERENTIAL[3];
	float GEAR_EFFICIENCY[9];
	float TORQUE_CONVERTER;
	float TORQUE_SPLIT;
	float CLUTCH_SLIP;
	float OPTIMAL_SHIFT;
	float SHIFT_SPEED;
	float FINAL_GEAR;

	// engine
	std::vector<float> TORQUE;
	float SPEED_LIMITER[2];
	std::vector<float> ENGINE_BRAKING;
	float FLYWHEEL_MASS;
	float MAX_RPM;
	float RED_LINE;
	float IDLE;

	// induction
	float LOW_BOOST;
	float SPOOL_TIME_DOWN;
	float VACUUM;
	float SPOOL;
	float SPOOL_TIME_UP;
	float PSI;
	float HIGH_BOOST;

	// nos
	float NOS_DISENGAGE = 2.0;
	float TORQUE_BOOST = 1.0;
	float FLOW_RATE = 3.0;
	float RECHARGE_MIN = 50;
	float NOS_CAPACITY = 5.0;
	float RECHARGE_MAX = 30;
	float RECHARGE_MAX_SPEED = 100;
	float RECHARGE_MIN_SPEED = 50;

	// pvehicle
	float TENSOR_SCALE[3];
};
extern std::vector<MWCarTuning> aCarTunings;  // mw_physics.cpp, from cars.inc
bool IsReformedTunings();

inline int GetCarTuning(const std::string& model) {
	for (auto& tuning : aCarTunings) {
		if (tuning.carName == model) return &tuning - &aCarTunings[0];
	}
	return -1;
}

#define TUNED_VALUE(value, delta) tmp.value = std::lerp(base->value, top->value, delta);

inline void GetLerpedCarTuning(MWCarTuning& tmp, const std::string& model, float brake, float drivetrain, float engine, float induction, float nitro, float suspension, float tire) {
	auto baseId = GetCarTuning(model);
	auto topId = GetCarTuning(model + "_top");
	auto base = baseId >= 0 ? &aCarTunings[baseId] : nullptr;
	auto top = topId >= 0 ? &aCarTunings[topId] : nullptr;
	if (!top && !base) return;  // (doesn't happen: such a car keeps the game's own physics)
	if (!top) {
		tmp = *base;
		return;
	}
	if (!base) {
		tmp = *top;
		return;
	}

	while (base->YAW_CONTROL.size() < top->YAW_CONTROL.size()) { base->YAW_CONTROL.push_back(0.0); }
	while (base->GEAR_RATIO.size() < top->GEAR_RATIO.size()) { base->GEAR_RATIO.push_back(0.0); }
	while (base->TORQUE.size() < top->TORQUE.size()) { base->TORQUE.push_back(0.0); }
	while (base->ENGINE_BRAKING.size() < top->ENGINE_BRAKING.size()) { base->ENGINE_BRAKING.push_back(0.0); }

	while (top->YAW_CONTROL.size() < base->YAW_CONTROL.size()) { top->YAW_CONTROL.push_back(0.0); }
	while (top->GEAR_RATIO.size() < base->GEAR_RATIO.size()) { top->GEAR_RATIO.push_back(0.0); }
	while (top->TORQUE.size() < base->TORQUE.size()) { top->TORQUE.push_back(0.0); }
	while (top->ENGINE_BRAKING.size() < base->ENGINE_BRAKING.size()) { top->ENGINE_BRAKING.push_back(0.0); }

	tmp = *base;

	brake = UMath::Clamp(brake, 0.0, 1.0);
	drivetrain = UMath::Clamp(drivetrain, 0.0, 1.0);
	engine = UMath::Clamp(engine, 0.0, 1.0);
	induction = UMath::Clamp(induction, 0.0, 1.0);
	nitro = UMath::Clamp(nitro, -1.0, 1.0);
	suspension = UMath::Clamp(suspension, 0.0, 1.0);
	tire = UMath::Clamp(tire, 0.0, 1.0);

	// brakes
	TUNED_VALUE(BRAKE_LOCK.Front, brake);
	TUNED_VALUE(BRAKE_LOCK.Rear, brake);
	TUNED_VALUE(BRAKES.Front, brake);
	TUNED_VALUE(BRAKES.Rear, brake);
	TUNED_VALUE(EBRAKE, brake);

	// chassis
	TUNED_VALUE(AERO_CG, suspension);
	TUNED_VALUE(AERO_COEFFICIENT, suspension);
	TUNED_VALUE(DRAG_COEFFICIENT, suspension);
	TUNED_VALUE(FRONT_WEIGHT_BIAS, suspension);
	TUNED_VALUE(RENDER_MOTION, suspension);
	TUNED_VALUE(RIDE_HEIGHT.Front, suspension);
	TUNED_VALUE(RIDE_HEIGHT.Rear, suspension);
	TUNED_VALUE(ROLL_CENTER, suspension);
	TUNED_VALUE(SHOCK_BLOWOUT, suspension);
	TUNED_VALUE(SHOCK_DIGRESSION.Front, suspension);
	TUNED_VALUE(SHOCK_DIGRESSION.Rear, suspension);
	TUNED_VALUE(SHOCK_EXT_STIFFNESS.Front, suspension);
	TUNED_VALUE(SHOCK_EXT_STIFFNESS.Rear, suspension);
	TUNED_VALUE(SHOCK_STIFFNESS.Front, suspension);
	TUNED_VALUE(SHOCK_STIFFNESS.Rear, suspension);
	TUNED_VALUE(SHOCK_VALVING.Front, suspension);
	TUNED_VALUE(SHOCK_VALVING.Rear, suspension);
	TUNED_VALUE(SPRING_PROGRESSION.Front, suspension);
	TUNED_VALUE(SPRING_PROGRESSION.Rear, suspension);
	TUNED_VALUE(SPRING_STIFFNESS.Front, suspension);
	TUNED_VALUE(SPRING_STIFFNESS.Rear, suspension);
	TUNED_VALUE(SWAYBAR_STIFFNESS.Front, suspension);
	TUNED_VALUE(SWAYBAR_STIFFNESS.Rear, suspension);
	TUNED_VALUE(TRAVEL.Front, suspension);
	TUNED_VALUE(TRAVEL.Rear, suspension);

	// tires
	TUNED_VALUE(DYNAMIC_GRIP.Front, tire);
	TUNED_VALUE(DYNAMIC_GRIP.Rear, tire);
	TUNED_VALUE(GRIP_SCALE.Front, tire);
	TUNED_VALUE(GRIP_SCALE.Rear, tire);
	TUNED_VALUE(STATIC_GRIP.Front, tire);
	TUNED_VALUE(STATIC_GRIP.Rear, tire);
	TUNED_VALUE(STEERING, tire);
	for (int i = 0; i < tmp.YAW_CONTROL.size(); i++) {
		TUNED_VALUE(YAW_CONTROL[i], tire);
	}
	TUNED_VALUE(YAW_SPEED, tire);

	// transmission
	for (int i = 0; i < tmp.GEAR_RATIO.size(); i++) {
		TUNED_VALUE(GEAR_RATIO[i], drivetrain);
	}
	for (int i = 0; i < 3; i++) {
		TUNED_VALUE(DIFFERENTIAL[i], drivetrain);
	}
	for (int i = 0; i < 9; i++) {
		TUNED_VALUE(GEAR_EFFICIENCY[i], drivetrain);
	}
	TUNED_VALUE(TORQUE_CONVERTER, drivetrain);
	TUNED_VALUE(TORQUE_SPLIT, drivetrain);
	TUNED_VALUE(CLUTCH_SLIP, drivetrain);
	TUNED_VALUE(OPTIMAL_SHIFT, drivetrain);
	TUNED_VALUE(SHIFT_SPEED, drivetrain);
	TUNED_VALUE(FINAL_GEAR, drivetrain);

	// engine
	for (int i = 0; i < tmp.TORQUE.size(); i++) {
		TUNED_VALUE(TORQUE[i], engine);
	}
	TUNED_VALUE(SPEED_LIMITER[0], engine);
	TUNED_VALUE(SPEED_LIMITER[1], engine);
	for (int i = 0; i < tmp.ENGINE_BRAKING.size(); i++) {
		TUNED_VALUE(ENGINE_BRAKING[i], engine);
	}
	TUNED_VALUE(FLYWHEEL_MASS, engine);
	TUNED_VALUE(MAX_RPM, engine);
	TUNED_VALUE(RED_LINE, engine);
	TUNED_VALUE(IDLE, engine);

	// nos
	if (nitro < 0.0) {
		tmp.FLOW_RATE = 0.0;
		tmp.NOS_CAPACITY = 40.0;
		tmp.NOS_DISENGAGE = 2.0;
		tmp.RECHARGE_MAX = 0.0;
		tmp.RECHARGE_MAX_SPEED = 0.0;
		tmp.RECHARGE_MIN = 0.0;
		tmp.RECHARGE_MIN_SPEED = 0.0;
		tmp.TORQUE_BOOST = 0.0;
	}
	else {
		tmp.FLOW_RATE = 3.0;
		tmp.NOS_CAPACITY = std::lerp(2.5, 5.0, nitro);
		tmp.NOS_DISENGAGE = 2.0;
		tmp.RECHARGE_MAX = 30;
		tmp.RECHARGE_MAX_SPEED = 100;
		tmp.RECHARGE_MIN = 50;
		tmp.RECHARGE_MIN_SPEED = 50;
		tmp.TORQUE_BOOST = std::lerp(0.75, 1.0, nitro);
	}

	// induction
	TUNED_VALUE(LOW_BOOST, induction);
	TUNED_VALUE(SPOOL_TIME_DOWN, induction);
	TUNED_VALUE(VACUUM, induction);
	TUNED_VALUE(SPOOL, induction);
	TUNED_VALUE(SPOOL_TIME_UP, induction);
	TUNED_VALUE(PSI, induction);
	TUNED_VALUE(HIGH_BOOST, induction);

	while (tmp.GEAR_RATIO[tmp.GEAR_RATIO.size()-1] <= 0.35) { tmp.GEAR_RATIO.pop_back(); }
}

inline float GetPhysicsTuningValue(float in, float max) {
	return (in * max) + 1.0;
}

inline void GetLerpedCarTuning(MWCarTuning& out, const std::string& model, const VehicleCustomizations* cust) {
	if (cust) {
		float brake = (cust->InstalledParts[CARSLOTID_BRAKE_PACKAGE].kit_num + 1) / 4.0;
		float drivetrain = (cust->InstalledParts[CARSLOTID_DRIVETRAIN_PACKAGE].kit_num + 1) / 4.0;
		float engine = (cust->InstalledParts[CARSLOTID_ENGINE_PACKAGE].kit_num + 1) / 4.0;
		float induction = (cust->InstalledParts[CARSLOTID_FORCED_INDUCTION_PACKAGE].kit_num + 1) / 4.0;
		float nitro = cust->InstalledParts[CARSLOTID_NITROUS_PACKAGE].kit_num / 3.0;
		float suspension = (cust->InstalledParts[CARSLOTID_SUSPENSION_PACKAGE].kit_num + 1) / 4.0;
		float tire = (cust->InstalledParts[CARSLOTID_TIRE_PACKAGE].kit_num + 1) / 4.0;
		GetLerpedCarTuning(out, model, brake, drivetrain, engine, induction, nitro, suspension, tire);

		if (IsReformedTunings()) {
			out.EBRAKE *= GetPhysicsTuningValue(cust->PhysicsTuning[REFORMED_HANDBRAKE_PRESSURE], 0.3);
			out.FINAL_GEAR *= GetPhysicsTuningValue(cust->PhysicsTuning[REFORMED_GEAR_RATIO_FINAL], 0.1);
			out.SWAYBAR_STIFFNESS.Front *= GetPhysicsTuningValue(cust->PhysicsTuning[REFORMED_SWAYBAR_STIFFNESS], -0.1);
			out.SWAYBAR_STIFFNESS.Rear *= GetPhysicsTuningValue(cust->PhysicsTuning[REFORMED_SWAYBAR_STIFFNESS], -0.1);
		}
	}
	else {
		return GetLerpedCarTuning(out, model, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0);
	}
}

inline Physics::Tunings* GetVehicleMWTunings(IVehicle* veh) {
	auto cust = veh->GetCustomizations();
	if (!cust) return nullptr;

	static Physics::Tunings tmp;
	memset(&tmp, 0, sizeof(tmp));
	if (IsReformedTunings()) {
		//tmp.Value[Physics::Tunings::NOS] = cust->PhysicsTuning[REFORMED_TURBO_BOOST_CONTROLLER];
		tmp.Value[Physics::Tunings::STEERING] = cust->PhysicsTuning[REFORMED_STEERING_SPEED];
	}
	else {
		tmp.Value[Physics::Tunings::NOS] = cust->PhysicsTuning[VehicleCustomizations::NITROUS];
		tmp.Value[Physics::Tunings::HANDLING] = cust->PhysicsTuning[VehicleCustomizations::TIRES];
	}
	return &tmp;
}
