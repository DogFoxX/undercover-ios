// From UndercoverMWPhysics by gaycoderprincess (../README.md), changed for this port. Mozilla Public License 2.0 (../LICENSE).
// The plugin's version of this is the game's own, Wheel::UpdatePosition and what goes with it, written anew; here the
// game's own is called. One difference: the plugin has the height above the ground with its sign turned in mNormal.w.
void WheelMW::Reset() {
	Guest(0x8268EF90, mGuest);
	mSurfaceStick = 0.0;
	mIntegral = {};
	mAirTime = 0.0;
	mVelocity = {};
	mCompression = 0.0;
	mNormal = {};
	mForce = {};
}

bool WheelMW::InitPosition(ICollisionBody* cb, IRigidBody *rb, double maxcompression) {
	auto mat = rb->GetTransform();
	mat.p = UMath::Vector4Make(*rb->GetPosition(), 1.0f);
	UMath::Vector3 dim;
	rb->GetDimension(&dim);
	return UpdatePosition(*rb->GetAngularVelocity(), *rb->GetLinearVelocity(), mat, {0,0,0}, 0.0, maxcompression, false, cb->GetWCollider(), dim.y * 2.0);
}

bool WheelMW::UpdatePosition(const UMath::Vector3 &body_av, const UMath::Vector3 &body_lv,
						   const UMath::Matrix4 &body_matrix, const UMath::Vector3 &cog,
						   float dT, float wheel_radius, bool usecache, const WCollider *collider, float vehicle_height) {
	Call& c = *Call::now;
	const uint32_t av = c.Scratch(16), lv = c.Scratch(16), matrix = c.Scratch(64), center = c.Scratch(16);
	StV3(av, body_av);
	StV3(lv, body_lv);
	StV3(center, cog);
	for (int i = 0; i < 16; ++i) StF(matrix + 4 * i, (&body_matrix.x.x)[i]);
	const bool result = Guest(0x8268F098, mGuest, av, lv, matrix, center, dT, wheel_radius, usecache,
							  collider ? rt::GuestAddr(collider) : 0u, vehicle_height).yes();
	mWorldArm = LdV3(mGuest + 144);
	mPosition = LdV3(mGuest + 96);
	mVelocity = LdV3(mGuest + 160);
	mNormal = {LdF(mGuest + 80), LdF(mGuest + 84), LdF(mGuest + 88), -LdF(mGuest + 92)};
	return result;
}
