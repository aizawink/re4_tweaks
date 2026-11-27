#pragma once
class cEm;
namespace aiza
{
void ChaosBeforeUpdate();
void ChaosAfterUpdate();
void ChaosOnSpawn(cEm* enemy);
void ChaosForgetActor(cEm* enemy);
void ChaosRequestBowling();
bool ChaosActorFlying(cEm* enemy);
bool ChaosWantsFireTrigger();
// Called only at the identified normal-handgun native trigger check.
bool ChaosNativeHandgunTrigger(bool nativeTrigger);
void ChaosRequestPulse();
void ChaosDrawOverlay();
}
