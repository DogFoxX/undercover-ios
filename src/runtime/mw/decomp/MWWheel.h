// From UndercoverMWPhysics by gaycoderprincess (../README.md), changed for this port. Mozilla Public License 2.0 (../LICENSE).
class WheelMW {
public:
	uint32_t mGuest;  // the game's own wheel, which does the ground, and which the game reads
	UMath::Vector4 mNormal;
	UMath::Vector3 mPosition;
	unsigned int mFlags;
	UMath::Vector3 mForce;
	float mAirTime;
	UMath::Vector3 mLocalArm;
	float mCompression;
	UMath::Vector3 mWorldArm;
	UMath::Vector3 mVelocity;
	float mSurfaceStick;
	UMath::Vector4 mIntegral;

	WheelMW(uint32_t guest, unsigned int flags) {
		mGuest = guest;
		mFlags = flags;
		Reset();
	}

	void Reset();
	bool InitPosition(ICollisionBody* cb, IRigidBody *rb, double maxcompression);
	bool UpdatePosition(const UMath::Vector3 &body_av, const UMath::Vector3 &body_lv,
							   const UMath::Matrix4 &body_matrix, const UMath::Vector3 &cog,
							   float dT, float wheel_radius, bool usecache, const WCollider *collider, float vehicle_height);

	const UMath::Vector4 &GetNormal() const {
		return mNormal;
	}

	const UMath::Vector3 &GetPosition() const {
		return mPosition;
	}

	void SetPosition(UMath::Vector3 &p) {
		mPosition = p;
		StV3(mGuest + 96, p);
	}

	void SetY(float y) {
		mPosition.y = y;
		StF(mGuest + 100, y);
	}

	const UMath::Vector3 &GetForce() const {
		return mForce;
	}

	void SetForce(const UMath::Vector3 &f) {
		mForce = f;
	}

	void IncAirTime(float dT) {
		mAirTime += dT;
	}

	void SetAirTime(float f) {
		mAirTime = f;
	}

	const UMath::Vector3 &GetLocalArm() const {
		return mLocalArm;
	}

	void SetLocalArm(UMath::Vector3 &arm) {
		mLocalArm = arm;
		StV3(mGuest + 128, arm);
	}

	const UMath::Vector3 &GetWorldArm() const {
		return mWorldArm;
	}

	float GetCompression() const {
		return mCompression;
	}

	void SetCompression(float c) {
		mCompression = UMath::Max(c, 0.0f);
		StF(mGuest + 140, mCompression);
	}

	const UMath::Vector3 &GetVelocity() const {
		return mVelocity;
	}

	bool IsOnGround() const {
		return mCompression > 0.0f;
	}

	void UpdateTime(float dT) {
		if (mSurfaceStick <= 0.0 || dT >= mSurfaceStick) mSurfaceStick = 0.0;
		else mSurfaceStick = mSurfaceStick - dT;
	}
};
