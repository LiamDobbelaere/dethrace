#ifndef _PHYSTEST_H_
#define _PHYSTEST_H_

#ifdef DETHRACE_PHYSTEST

#include "dr_types.h"

int PhysTest_ParseArgs(int* pIndex, int argc, char* argv[]);
int PhysTest_Active(void);
void PhysTest_Stage(const char* pName);
int PhysTest_Clock(tU32* pNow);
void PhysTest_DoGame(void);
void PhysTest_Finish(void);
void PhysTest_Frame(void);
void PhysTest_OverrideKeys(tCar_spec* pCar);
void PhysTest_Camera(void);
void PhysTest_AfterPhysicsStep(void);
void PhysTest_Damage(tCar_spec* pCar, int pType, float pMagnitude, float pNastiness, int pRoll);
void PhysTest_Probe(tCar_spec* pCar, const char* pName, br_scalar* pD, br_vector3* pWheel_pos);
int PhysTest_TakeNormaliseReset(void);
int PhysTest_TakeSlideReset(void);
void PhysTest_Wobble(const char* pKind, double pA, double pB, double pC);
void PhysTest_CrushPoint(tCar_spec* pCar, int pPoint, br_vector3* pEnergy, br_scalar pTotal, br_vector3* pMovement, br_vector3* pBend, br_vector3* pTarget);
void PhysTest_Crush(tCar_spec* pCar, br_vector3* pPosition, br_vector3* pForce_car_space, tCar_spec* pCar2);

#endif

#endif
