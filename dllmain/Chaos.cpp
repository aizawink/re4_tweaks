#include "dllmain.h"
#include "Game.h"
#include "Settings.h"
#include "Chaos.h"
#include "ChaosCore.h"
#include "Director.h"
#include "DirectorCore.h"
#include "Utils.h"
#include "imgui.h"
#include <atomic>
#include <cstdio>
#include <unordered_map>
#include <unordered_set>

namespace aiza
{
namespace
{
struct Rate
{
    float original=1, applied=1;
    bool changed=false;
    void Apply(cEm* actor, float factor)
    {
        original=actor->Motion_1D8.Seq_speed_C0;
        if (!std::isfinite(original) || original<=0) return;
        applied=Bound(original*factor, 0.05f, 40, original);
        actor->Motion_1D8.Seq_speed_C0=applied;
        changed=true;
    }
    // Movement rates may be read outside the scheduler. Hold the value
    // across updates, retaining an owned native baseline instead of compounding.
    // If native code writes another value, adopt it as the new baseline.
    void Hold(cEm* actor, float factor)
    {
        if (factor==1) { Restore(actor); return; }
        const float observed=actor->Motion_1D8.Seq_speed_C0;
        if (!changed || observed!=applied) original=observed;
        changed=false;
        if (!std::isfinite(original) || original<=0) return;
        applied=Bound(original*factor,0.05f,50,original);
        if (applied==original) return;
        actor->Motion_1D8.Seq_speed_C0=applied;
        changed=true;
    }
    void Restore(cEm* actor)
    {
        // Keep intentional native rate changes, e.g. weapon/animation switches.
        if (changed && actor->Motion_1D8.Seq_speed_C0==applied)
            actor->Motion_1D8.Seq_speed_C0=original;
        changed=false;
    }
};
struct Enemy
{
    unsigned id=0, index=255, launches=0;
    uint32_t guid=0;
    int hpBefore=0;
    float cooldown=0;
    Point before;
    Rate rate;
    Flight flight;
};
struct Scene
{
    GLOBAL_WK* globals=nullptr;
    cPlayer* player=nullptr;
    cEmMgr* manager=nullptr;
    void* array=nullptr;
    void* room=nullptr;
    uint16_t roomNumber=0;
    uint8_t routine=255;
    bool operator==(const Scene& other) const
    {
        return globals==other.globals && player==other.player && manager==other.manager &&
            array==other.array && room==other.room && roomNumber==other.roomNumber && routine==other.routine;
    }
};
Scene scene;
std::unordered_map<cEm*, Enemy> enemies;
Rate playerRate;
Rate playerMovementRate;
uint32_t playerMovementGuid=0;
unsigned playerMovementId=0;
Point playerMovementBefore;
float requestedMovementFactor=1;
std::atomic<float> movementRateShown{1};
std::atomic<unsigned> enemySpeedCount{0};
ULONGLONG lastSpeedReport=0;
std::string speedBlock;
std::atomic<bool> pulseRequest{false}, bowlingRequest{false};
std::atomic<unsigned> flyingCount{0};
bool wantsFire=false, pulseThisFrame=false, activeFrame=false, ammoInjected=false;
// Track real native-check visits separately from requested synthetic input.
bool rapidFireFrame=false;
unsigned fireItem=0, nativeChecks=0, nativeRepeats=0, fireFrames=0, observedAmmoSpent=0;
int ammoBefore=-1;
ULONGLONG lastFireReport=0;
bool fireSession=false, previousAim=false, previousHeld=false;
unsigned previousFireItem=0;
int weaponNo=-1;
float deltaSeconds=0;
ULONGLONG previousTick=0, lastFireTick=0;
bool f6Down=false, f7Down=false, f9Down=false;
bool bowlingThisFrame=false;

Point Read(cEm* actor) { return {actor->pos_94.x, actor->pos_94.y, actor->pos_94.z}; }
void Place(cEm* actor, Point position)
{
    if (!Finite(position)) return;
    actor->pos_94=Vec(position.x, position.y, position.z);
    actor->pos_old_110=actor->pos_94;
    actor->matUpdate();
}
Scene CurrentScene()
{
    Scene result;
    result.globals=GlobalPtr(); result.player=PlayerPtr(); result.manager=EmMgrPtr();
    if (result.manager) result.array=result.manager->m_Array_4;
    if (result.globals) {
        result.room=result.globals->pRoom_40;result.routine=result.globals->Rno0_20;
        // Native options suspend the same world: allow normal flight cancellation.
        // Loading routines instead invalidate identities without restoring old positions.
        if(result.routine==uint8_t(GLOBAL_WK::Routine0::Option)) result.routine=uint8_t(GLOBAL_WK::Routine0::MainLoop);
    }
    if (RoomData) result.roomNumber=RoomData->m_RoomNo_E;
    return result;
}
// ESL index 255 means "not spawned by ESL", not "not an enemy".
// Only accept initialized, visible, non-scripted whitelist humanoids on that path.
// Do not enable flight for arbitrary cutscene objects or heavy/boss actors.
bool NativeNonESLHumanoid(cEm& em)
{
    return em.IsValid() && !em.IsSpawnedByESL() && IsChaosTarget(em.id_100, false) &&
        em.IsTransSet() && em.pModelInfo_15C && em.nParts_102>0 && !em.sce_func_398 &&
        (em.r_no_0_FC==uint8_t(cEm::Routine0::Move) || em.r_no_0_FC==uint8_t(cEm::Routine0::Damage));
}
bool Supported(cEm& em)
{
    return em.IsValid() && (em.IsSpawnedByESL() || DirectorOwns(&em) || NativeNonESLHumanoid(em)) &&
        IsChaosTarget(em.id_100, re4t::cfg->bChaosIncludeHeavy) &&
        em.r_no_0_FC!=uint8_t(cEm::Routine0::Init) && Finite(Read(&em));
}
const char* BlockReason(const Scene& s)
{
    if (!s.globals) return "no-global";
    if (!s.player) return "no-player";
    if (!s.manager || !s.array) return "no-enemy-pool";
    if (!s.player->IsValid() || s.player->hp_324<=0) return "player-invalid-or-dead";
    auto* g=s.globals;
    if (g->Rno0_20!=uint8_t(GLOBAL_WK::Routine0::MainLoop)) return "not-main-loop";
    if (FlagIsSet(g->flags_STATUS_0_501C,uint32_t(Flags_STATUS::STA_EVENT))) return "STA_EVENT";
    if (FlagIsSet(g->flags_STATUS_0_501C,uint32_t(Flags_STATUS::STA_MOVIE_ON))) return "STA_MOVIE_ON";
    if (FlagIsSet(g->flags_STATUS_0_501C,uint32_t(Flags_STATUS::STA_MOVIE2_ON))) return "STA_MOVIE2_ON";
    if (FlagIsSet(g->flags_STATUS_0_501C,uint32_t(Flags_STATUS::STA_SUB_SCRN))) return "STA_SUB_SCRN";
    if (FlagIsSet(g->flags_STATUS_0_501C,uint32_t(Flags_STATUS::STA_DIEDEMO))) return "STA_DIEDEMO";
    if (FlagIsSet(g->flags_STATUS_0_501C,uint32_t(Flags_STATUS::STA_PL_BOAT))) return "STA_PL_BOAT";
    if (FlagIsSet(g->flags_STATUS_0_501C,uint32_t(Flags_STATUS::STA_PL_LADDER))) return "STA_PL_LADDER";
    if (FlagIsSet(g->flags_STOP_0_170,uint32_t(Flags_STOP::SPF_PL))) return "SPF_PL";
    if (FlagIsSet(g->flags_STOP_0_170,uint32_t(Flags_STOP::SPF_EM))) return "SPF_EM";
    if (FlagIsSet(g->Flags_SYSTEM_0_54,uint32_t(Flags_SYSTEM::SYS_ROOMJUMP))) return "SYS_ROOMJUMP";
    return nullptr;
}
bool Blocked(const Scene& s) { return BlockReason(s)!=nullptr; }

// Separate speed selection from the launch whitelist. The source's existing
// CatalogHumanoid/EmNames identify these non-merchant combat actors.
bool EnemySpeedTarget(cEm& em, cPlayer* player)
{
    const bool known=CatalogHumanoid(em.id_100) || em.id_100==0x42 ||
        em.id_100==0x43 || em.id_100==0x44 ||
        (re4t::cfg->bChaosIncludeHeavy && em.id_100==0x2B) ||
        (DirectorOwns(&em) && CatalogTarget(em.id_100,true));
    return &em!=player && known && em.IsValid() && em.IsTransSet() && em.pModelInfo_15C &&
        em.nParts_102>0 && em.hp_324>0 && !em.sce_func_398 &&
        !em.pEmCatch_3C0 && (!player || player->m_pEm_558!=&em) &&
        (em.r_no_0_FC==uint8_t(cEm::Routine0::Move) || em.r_no_0_FC==uint8_t(cEm::Routine0::Damage)) &&
        Finite(Read(&em));
}
float EnemySpeedFactor(cEm& em, cPlayer* player)
{
    if (!EnemySpeedTarget(em,player)) return 1;
    const float global=re4t::cfg->bChaosEnemySpeed ? Bound(re4t::cfg->fChaosEnemySpeed,0.1f,30,2) : 1;
    return Bound(global*DirectorEnemyFactor()*DirectorEliteSpeed(&em),0.1f,50,1);
}
float MovementFactor(const Scene& s, uint64_t keys)
{
    if (!re4t::cfg->bChaosFastRun || re4t::cfg->bTrainerPlayerSpeedOverride ||
        !s.player || !s.globals || s.player->pEmCatch_3C0 ||
        FlagIsSet(s.globals->flags_STATUS_0_501C,uint32_t(Flags_STATUS::STA_PL_ACTION))) return 1;
    const uint64_t directions=uint64_t(KEY_BTN::KEY_FORWARD)|uint64_t(KEY_BTN::KEY_BACK)|
        uint64_t(KEY_BTN::KEY_LEFT)|uint64_t(KEY_BTN::KEY_RIGHT);
    if (!(keys&directions) || (keys&uint64_t(KEY_BTN::KEY_KAMAE)) ||
        (keys&uint64_t(KEY_BTN::KEY_KAMAE_KNIFE)) ||
        (!re4t::cfg->bChaosSpeedWalk && !(keys&uint64_t(KEY_BTN::KEY_RUN)))) return 1;
    return Bound(re4t::cfg->fChaosRunSpeed,0.1f,50,5);
}
void RestorePlayerMovement(const Scene& current)
{
    // A player can survive a room transition. Only restore an owned value
    // if the current live player is the same object/identity as our snapshot.
    if (playerMovementRate.changed && current.player && current.player==scene.player &&
        current.player->IsValid() && current.player->guid_F8==playerMovementGuid &&
        current.player->id_100==playerMovementId)
        playerMovementRate.Restore(current.player);
    playerMovementRate={};
    movementRateShown=1;
}
void RestoreMovementOwners(const Scene& current)
{
    RestorePlayerMovement(current);
    // Never dereference actors remembered from a previous room or pool.
    if (current==scene && current.manager && current.array)
        for (auto& em:*current.manager)
        {
            auto it=enemies.find(&em);
            if (it!=enemies.end() && em.IsValid() &&
                it->second.guid==em.guid_F8 && it->second.id==em.id_100 &&
                it->second.index==em.emListIndex_3A0)
                it->second.rate.Restore(&em);
        }
    enemySpeedCount=0;
}
float HorizontalDelta(Point a, Point b)
{
    if (!Finite(a) || !Finite(b)) return 0;
    const float x=a.x-b.x,z=a.z-b.z;
    const float d=std::sqrt(x*x+z*z);
    return std::isfinite(d) && d<=8000 ? d : 0;
}
void SpeedBlockReport(const char* reason)
{
    if (!re4t::cfg->bChaosFastRun && !re4t::cfg->bChaosEnemySpeed && speedBlock.empty()) return;
    const std::string current=reason ? reason : "none";
    if (current!=speedBlock)
    {
        speedBlock=current;
        spd::log()->info("[AIZA_STEP3] speed block={}",speedBlock);
    }
}

// One read-only actor dump per F7 request, never a per-frame log flood.
void PulseProbe(const Scene& s, const char* reason)
{
    spd::log()->info("[AIZA_STEP1] F7 room={:04X} master={} block={} routine={}",
        unsigned(s.roomNumber), int(re4t::cfg->bChaosEnabled), reason ? reason : "none", unsigned(s.routine));
    // During transitions the pool may not describe the current room.
    if (!s.globals || !s.manager || !s.array || !s.player ||
        s.globals->Rno0_20!=uint8_t(GLOBAL_WK::Routine0::MainLoop) ||
        FlagIsSet(s.globals->Flags_SYSTEM_0_54,uint32_t(Flags_SYSTEM::SYS_ROOMJUMP))) return;
    const Point player=Read(s.player);
    const float radius=Bound(re4t::cfg->fChaosPulseRadius,200,6000,2500);
    unsigned live=0, eligible=0, nearby=0, printed=0;
    for (auto& em : *s.manager)
    {
        if (!em.IsValid()) continue;
        ++live;
        const Point p=Read(&em);
        const bool supported=Supported(em);
        const bool inRange=Finite(p) && Finite(player) && Distance2(p,player)<=radius*radius;
        eligible+=supported && em.hp_324>0 ? 1u : 0u;
        nearby+=supported && em.hp_324>0 && inRange ? 1u : 0u;
        if (printed++<64)
            spd::log()->info("[AIZA_STEP1] actor id={:02X} esl={} guid={:08X} hp={} routine={} trans={} script={} model={} supported={} range={} pos={:.1f},{:.1f},{:.1f}",
                unsigned(em.id_100),unsigned(em.emListIndex_3A0),unsigned(em.guid_F8),int(em.hp_324),unsigned(em.r_no_0_FC),
                int(em.IsTransSet()),int(em.sce_func_398!=nullptr),int(em.pModelInfo_15C!=nullptr),int(supported),int(inRange),p.x,p.y,p.z);
    }
    spd::log()->info("[AIZA_STEP1] scan live={} eligible={} nearby={} radius={:.0f} Leon={:.1f},{:.1f},{:.1f}",
        live,eligible,nearby,radius,player.x,player.y,player.z);
}
void CancelCurrentFlights(const Scene& current)
{
    // Enumerate the *current* manager before touching any previously held pointer.
    if (current.manager && current.array && current==scene)
        for (auto& em : *current.manager)
        {
            auto it=enemies.find(&em);
            if (it!=enemies.end() && em.IsValid() && it->second.id==em.id_100 &&
                it->second.index==em.emListIndex_3A0 && it->second.guid==em.guid_F8 && it->second.flight.active)
                Place(&em, it->second.flight.Cancel());
        }
    enemies.clear(); flyingCount=0;
}
void Hotkeys()
{
    const bool f6=(GetAsyncKeyState(VK_F6)&0x8000)!=0;
    const bool f7=(GetAsyncKeyState(VK_F7)&0x8000)!=0;
    const bool f9=(GetAsyncKeyState(VK_F9)&0x8000)!=0;
    DWORD pid=0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (pid==GetCurrentProcessId())
    {
        if (f6 && !f6Down)
        {
            re4t::cfg->bChaosEnabled=!re4t::cfg->bChaosEnabled;
            re4t::cfg->HasUnsavedChanges=true;
            spd::log()->info("[Aiza Chaos] F6 master {}", re4t::cfg->bChaosEnabled ? "ON" : "OFF");
        }
        if (f7 && !f7Down) pulseRequest=true;
        if (f9 && !f9Down) bowlingRequest=true;
    }
    f6Down=f6; f7Down=f7; f9Down=f9;
}
unsigned ActiveFlights()
{
    unsigned count=0;
    for (const auto& entry : enemies) count+=entry.second.flight.active ? 1u : 0u;
    return count;
}
bool Launch(cEm* actor, Enemy& state, Point player, const char* reason, int mode=-1)
{
    if (state.flight.active || state.cooldown>0 || ActiveFlights()>=16) return false;
    const int configured=mode<0 ? DirectorFlightMode(re4t::cfg->iChaosLaunchMode) : mode;
    const unsigned token=state.index==255 ? state.guid : state.index;
    const int style=RouletteMode(configured,uint32_t(re4t::cfg->iDirectorSeed),state.id,token,state.launches++);
    state.flight.Start(Read(actor), player, style,
        re4t::cfg->fChaosLaunchHeight, re4t::cfg->fChaosFlightDuration, re4t::cfg->fChaosLaunchSpread);
    state.cooldown=Bound(re4t::cfg->fChaosLaunchCooldown, 0.2f, 5, 0.7f);
    spd::log()->info("[Aiza Chaos] Launch {} ESL {} id {:02X} mode {}",
        reason, state.index, state.id, style);
    return state.flight.active;
}
}

void ChaosOnSpawn(cEm* enemy)
{
    // Existing native spawn hooks tell us when a manager slot is reused.
    // Never restore old motion/flight state to a newly spawned object.
    if (enemy && enemy->r_no_0_FC==uint8_t(cEm::Routine0::Init))
        enemies.erase(enemy);
}
void ChaosForgetActor(cEm* enemy) { enemies.erase(enemy); }
bool ChaosActorFlying(cEm* enemy) {auto it=enemies.find(enemy);return it!=enemies.end() && it->second.guid==enemy->guid_F8 && it->second.flight.active;}
void ChaosRequestPulse() { pulseRequest=true; }
void ChaosRequestBowling() { bowlingRequest=true; }
bool ChaosWantsFireTrigger() { return wantsFire; }

namespace
{
int ReadEquippedAmmo(unsigned item)
{
    // SDK cItem::getAmmo is read-only. Match ID to avoid comparing switched weapons.
    if (!ItemMgr || !ItemMgr->m_pWep_C || unsigned(ItemMgr->m_pWep_C->id_0)!=item) return -1;
    return ItemMgr->m_pWep_C->getAmmo();
}
void FireReport(const char* reason)
{
    spd::log()->info("[AIZA_STEP2] {} item={} frames={} native_checks={} native_repeat={} ammo_consumed_observed={}",
        reason,fireItem,fireFrames,nativeChecks,nativeRepeats,observedAmmoSpent);
}
void EndFireSession()
{
    if (fireSession) FireReport("stop");
    fireSession=false; nativeChecks=0; nativeRepeats=0; fireFrames=0; observedAmmoSpent=0;
    ammoBefore=-1; fireItem=0; lastFireReport=0;
}
}
bool ChaosNativeHandgunTrigger(bool nativeTrigger)
{
    // This callback is active only inside our scheduler window, and cannot
    // initiate firing merely because aim is held. Never alter Matilda input.
    if (!activeFrame || !fireSession || !re4t::cfg || !re4t::cfg->bChaosEnabled ||
        !wantsFire || fireItem==3 || !bio4::joyFireOn) return nativeTrigger;
    ++nativeChecks;
    if (nativeTrigger) return true;
    const Scene current=CurrentScene();
    if (!(current==scene) || Blocked(current) || !current.player->Wep_7D8 ||
        !current.player->Wep_7D8->m_pWep_34 ||
        unsigned(current.player->Wep_7D8->m_pWep_34->itemId_350)!=fireItem) return nativeTrigger;
    const uint64_t keys=Key_btn_on();
    if (!(keys&uint64_t(KEY_BTN::KEY_KAMAE)) ||
        (!bio4::joyFireOn() && !(keys&uint64_t(KEY_BTN::KEY_FIRE)))) return nativeTrigger;
    if (rapidFireFrame) current.player->Wep_7D8->m_ShotTimer_23=0;
    if (++nativeRepeats==1)
        spd::log()->info("[AIZA_STEP2] native wep02 accepted held-fire repeat item={}",fireItem);
    return true;
}

void ChaosBeforeUpdate()
{
    wantsFire=false; rapidFireFrame=false; activeFrame=false; weaponNo=-1; pulseThisFrame=false; ammoBefore=-1;
    if (!re4t::cfg) return;
    static bool announced=false;
    if (!announced)
    {
        announced=true;
        spd::log()->info("[AIZA_STEP1] scheduler active: F7 shockwave diagnostic and guarded non-ESL humanoids");
    }
    Hotkeys();
    // Restore only values still owned by this mod, before Director may change
    // the scene or create actors. Reapply once using the current native baseline.
    RestoreMovementOwners(CurrentScene());
    DirectorBeforeUpdate();
    const auto now=GetTickCount64();
    deltaSeconds=previousTick ? Bound(float(now-previousTick)/1000, 0, 0.1f, 0) : 0;
    previousTick=now;
    const Scene current=CurrentScene();
    if (!(current==scene))
    {
        EndFireSession();
        enemies.clear(); playerRate={}; ammoInjected=false; lastFireTick=0;
        flyingCount=0; scene=current;
    }
    const char* block=BlockReason(current);
    if (pulseRequest.load()) PulseProbe(current, re4t::cfg->bChaosEnabled ? block : "master-off");
    SpeedBlockReport(re4t::cfg->bChaosEnabled ? block : "master-off");
    if (!re4t::cfg->bChaosEnabled || block)
    {
        requestedMovementFactor=1;
        EndFireSession();
        previousAim=false; previousHeld=false; previousFireItem=0;
        CancelCurrentFlights(current);
        pulseRequest=false; bowlingRequest=false;
        return;
    }
    activeFrame=true;
    pulseThisFrame=pulseRequest.exchange(false);
    bowlingThisFrame=bowlingRequest.exchange(false) && re4t::cfg->bChaosBowling;
    auto* player=current.player;
    const uint64_t keys=Key_btn_on();
    const bool aiming=(keys&uint64_t(KEY_BTN::KEY_KAMAE))!=0;
    const bool nativeHeld=bio4::joyFireOn && bio4::joyFireOn();
    const bool held=nativeHeld || (keys&uint64_t(KEY_BTN::KEY_FIRE))!=0;
    const bool firing=aiming && held;
    unsigned item=0;
    if (player->Wep_7D8 && player->Wep_7D8->m_pWep_34)
        item=unsigned(player->Wep_7D8->m_pWep_34->itemId_350);
    if (firing && IsChaosGun(item) && bio4::WeaponId2WeaponNo)
    {
        lastFireTick=now;
        weaponNo=int(bio4::WeaponId2WeaponNo(ITEM_ID(item)));
    }
    else if (now-lastFireTick<350 && IsChaosGun(item) && bio4::WeaponId2WeaponNo)
        weaponNo=int(bio4::WeaponId2WeaponNo(ITEM_ID(item)));

    requestedMovementFactor=MovementFactor(current,keys);
    playerMovementBefore=Read(player);
    playerMovementGuid=player->guid_F8;
    playerMovementId=player->id_100;
    float speed=1;
    const float directorFire=DirectorFireFactor();
    const bool rapidEnabled=re4t::cfg->bChaosFastFire || directorFire>1;
    const bool repeatEnabled=re4t::cfg->bChaosAutoFire || rapidEnabled;
    if (repeatEnabled && (aiming!=previousAim || held!=previousHeld || item!=previousFireItem))
        spd::log()->info("[AIZA_STEP2] input aim={} held={} native_held={} item={} supported={} rapid={}",
            int(aiming),int(held),int(nativeHeld),item,int(IsChaosGun(item)),int(rapidEnabled));
    previousAim=aiming; previousHeld=held; previousFireItem=item;
    const bool eligible=repeatEnabled && firing && IsChaosGun(item) && player->Wep_7D8 && player->Wep_7D8->m_pWep_34;
    if (fireSession && (!eligible || fireItem!=item)) EndFireSession();
    if (eligible)
    {
        if (!fireSession)
        {
            fireSession=true; fireItem=item; lastFireReport=now;
            spd::log()->info("[AIZA_STEP2] start item={} timer={} auto={} rapid={} matilda_native={}",
                item,unsigned(player->Wep_7D8->m_ShotTimer_23),int(re4t::cfg->bChaosAutoFire),int(rapidEnabled),int(item==3));
        }
        ++fireFrames;
        ammoBefore=ReadEquippedAmmo(item);
        // Preserve the native Matilda burst trigger implementation.
        wantsFire=item!=3;
        rapidFireFrame=rapidEnabled;
        if (rapidFireFrame)
        {
            speed=Bound((re4t::cfg->bChaosFastFire ? re4t::cfg->fChaosFireSpeed : 1)*directorFire, 1, 30, 12);
            player->Wep_7D8->m_ShotTimer_23=0;
        }
    }
    // BRRRT retains the stage-2 transient rate. Movement is separate,
    // never multiplied on top of rapid-fire animation speed.
    playerRate={};
    if (speed!=1) playerRate.Apply(player, speed);
    else if (requestedMovementFactor!=1) playerMovementRate.Hold(player,requestedMovementFactor);
    ammoInjected=re4t::cfg->bChaosInfiniteAmmo &&
        !FlagIsSet(current.globals->flags_DEBUG_0_60, uint32_t(Flags_DEBUG::DBG_INF_BULLET));
    if (ammoInjected) FlagSet(current.globals->flags_DEBUG_0_60, uint32_t(Flags_DEBUG::DBG_INF_BULLET), true);

    for (auto& em : *current.manager)
    {
        if (!em.IsValid() || em.r_no_0_FC==uint8_t(cEm::Routine0::Init)) continue;
        const float directorSpeed=DirectorEliteSpeed(&em);
        if (!Supported(em) && !DirectorOwns(&em) && directorSpeed==1 &&
            !EnemySpeedTarget(em,player)) continue;
        auto& state=enemies[&em];
        if (state.id!=em.id_100 || state.index!=em.emListIndex_3A0 || state.guid!=em.guid_F8) state={};
        state.id=em.id_100; state.index=em.emListIndex_3A0; state.guid=em.guid_F8;
        state.hpBefore=em.hp_324; state.before=Read(&em);
        state.cooldown=std::max(0.0f, state.cooldown-deltaSeconds);
        state.rate={};
        const float enemyFactor=EnemySpeedFactor(em,player);
        if (!state.flight.active && enemyFactor!=1)
            state.rate.Hold(&em,enemyFactor);
    }
}

void ChaosAfterUpdate()
{
    if (!activeFrame) return;
    activeFrame=false;
    wantsFire=false;
    rapidFireFrame=false;
    const Scene current=CurrentScene();
    if (!(current==scene))
    {
        EndFireSession();
        RestorePlayerMovement(current);
        enemySpeedCount=0;
        enemies.clear(); playerRate={}; flyingCount=0;
        // Global work may survive a room change, so restore only our own flag.
        if (ammoInjected && current.globals==scene.globals && current.globals)
            FlagSet(current.globals->flags_DEBUG_0_60, uint32_t(Flags_DEBUG::DBG_INF_BULLET), false);
        ammoInjected=false;
        return;
    }
    if (fireSession)
    {
        const int after=ReadEquippedAmmo(fireItem);
        if (ammoBefore>=0 && after>=0 && after<ammoBefore)
            observedAmmoSpent+=unsigned(ammoBefore-after);
        const auto now=GetTickCount64();
        if (now-lastFireReport>=1000)
        {
            FireReport("active"); lastFireReport=now;
        }
    }
    playerRate.Restore(current.player);
    if (ammoInjected) FlagSet(current.globals->flags_DEBUG_0_60, uint32_t(Flags_DEBUG::DBG_INF_BULLET), false);
    ammoInjected=false;
    std::unordered_set<cEm*> present;
    const bool blocked=Blocked(current) || !re4t::cfg->bChaosEnabled;
    const bool nativePlayerOverwrite=playerMovementRate.changed &&
        current.player->Motion_1D8.Seq_speed_C0!=playerMovementRate.applied;
    const float nativePlayerAfter=current.player->Motion_1D8.Seq_speed_C0;
    if (blocked || !current.player->IsValid() || current.player->guid_F8!=playerMovementGuid ||
        current.player->id_100!=playerMovementId)
        RestorePlayerMovement(current);
    else if (requestedMovementFactor!=1 && MovementFactor(current,Key_btn_on())!=1)
        playerMovementRate.Hold(current.player,requestedMovementFactor);
    else
        playerMovementRate.Restore(current.player);
    movementRateShown=playerMovementRate.changed ? playerMovementRate.applied : 1;
    const Point player=Read(current.player);
    const float radius=Bound(re4t::cfg->fChaosPulseRadius, 200, 6000, 2500);
    bool meleeHit=false;
    unsigned pulseCandidates=0, pulseLaunched=0;
    for (auto& em : *current.manager)
    {
        auto it=enemies.find(&em);
        if (it==enemies.end() || !em.IsValid()) continue;
        auto& state=it->second;
        if (state.id!=em.id_100 || state.index!=em.emListIndex_3A0 || state.guid!=em.guid_F8) continue;
        present.insert(&em);
        if (blocked || !Supported(em))
        {
            if (state.flight.active) Place(&em, state.flight.Cancel());
            continue;
        }
        // Do not overwrite a native teleport or event transition within this frame.
        if (Distance2(Read(&em), state.before)>8000.0f*8000.0f)
        {
            state.flight.active=false;
            continue;
        }
        const auto& damage=em.m_DmgInfo_328;
        const bool shotHit=(re4t::cfg->bChaosLaunchShots || DirectorForceLaunch()) && state.hpBefore>0 &&
            em.hp_324<state.hpBefore && weaponNo>=0 && int(damage.m_Wep_6)==weaponNo &&
            (damage.m_Flag_4!=0 || damage.m_Timer_5!=0);
        if(re4t::cfg->bChaosAutoBowling && state.hpBefore>0 && em.hp_324<state.hpBefore &&
            weaponNo<0 && FlagIsSet(current.globals->flags_STATUS_0_501C,uint32_t(Flags_STATUS::STA_PL_ACTION)) &&
            FrontCone(player,Read(&em),current.player->ang_A0.y,900)) meleeHit=true;
        if (shotHit) Launch(&em, state, player, "shot");
        if (pulseThisFrame && em.hp_324>0 && Distance2(Read(&em), player)<=radius*radius)
        {
            ++pulseCandidates;
            if (Launch(&em, state, player, "F7 pulse")) ++pulseLaunched;
        }
        if (state.flight.active) Place(&em, state.flight.Step(deltaSeconds));
    }
    if(!blocked && re4t::cfg->bChaosBowling && (bowlingThisFrame || meleeHit))
        for(auto& em:*current.manager) {
            auto it=enemies.find(&em);
            if(it!=enemies.end() && present.count(&em) && em.IsValid() && em.hp_324>0 && Supported(em) &&
                FrontCone(player,Read(&em),current.player->ang_A0.y,Bound(re4t::cfg->fChaosBowlingRadius,200,2500,1200)))
                Launch(&em,it->second,player,meleeHit ? "melee bowling" : "F9 bowling",1);
        }
    // Retain speed through subsequent native animation/AI phases, but never
    // retain it on a dead, grabbed, scripted, or flying actor. Flight and
    // spawn/replace ownership are otherwise unchanged.
    unsigned speedTargets=0, nativeOverwrites=0, sampleId=0;
    float sampleRate=1, sampleDistance=0;
    for (auto& em:*current.manager)
    {
        auto it=enemies.find(&em);
        if (it==enemies.end() || !present.count(&em) || !em.IsValid()) continue;
        auto& state=it->second;
        if (state.guid!=em.guid_F8 || state.id!=em.id_100 || state.index!=em.emListIndex_3A0) continue;
        if (state.rate.changed && em.Motion_1D8.Seq_speed_C0!=state.rate.applied) ++nativeOverwrites;
        const float factor=blocked || state.flight.active ? 1 : EnemySpeedFactor(em,current.player);
        state.rate.Hold(&em,factor);
        if (state.rate.changed)
        {
            if (speedTargets==0)
            {
                sampleId=em.id_100; sampleRate=state.rate.applied;
                sampleDistance=HorizontalDelta(state.before,Read(&em));
            }
            ++speedTargets;
        }
    }
    enemySpeedCount=speedTargets;
    const auto speedNow=GetTickCount64();
    if ((re4t::cfg->bChaosFastRun || re4t::cfg->bChaosEnemySpeed) &&
        (!lastSpeedReport || speedNow-lastSpeedReport>=1000))
    {
        lastSpeedReport=speedNow;
        spd::log()->info("[AIZA_STEP3] room={:04X} Leon_requested={:.2f} Leon_native_after={:.2f} Leon_held={:.2f} Leon_rewritten={} native_trainer={} Leon_delta={:.1f} enemy_requested={:.2f} enemy_active={} enemy_rewritten={} sample_id={:02X} sample_rate={:.2f} sample_delta={:.1f}",
            unsigned(current.roomNumber),requestedMovementFactor,nativePlayerAfter,movementRateShown.load(),int(nativePlayerOverwrite),
            int(re4t::cfg->bTrainerPlayerSpeedOverride),HorizontalDelta(playerMovementBefore,player),
            re4t::cfg->bChaosEnemySpeed ? re4t::cfg->fChaosEnemySpeed : 1,speedTargets,nativeOverwrites,sampleId,sampleRate,sampleDistance);
    }
    for (auto it=enemies.begin(); it!=enemies.end(); )
        if (!present.count(it->first)) it=enemies.erase(it); else ++it;
    flyingCount=ActiveFlights();
    if (pulseThisFrame)
        spd::log()->info("[AIZA_STEP1] F7 result candidates={} launched={} flights={} block={}",
            pulseCandidates,pulseLaunched,flyingCount.load(),blocked ? "after-update" : "none");
}

void ChaosDrawOverlay()
{
    if (!re4t::cfg || !re4t::cfg->bChaosShowHUD) return;
    char text[256];
    std::snprintf(text, sizeof(text), "AIZA CHAOS STEP 3 %s | F6 ON/OFF | F7 Shockwave | F9 Bowling\nMove %.1fx (held %.1fx) | Fire %.1fx | Enemy %.1fx (%u active) | Flying %u/16",
        re4t::cfg->bChaosEnabled ? "ON" : "OFF",
        re4t::cfg->bChaosEnabled && re4t::cfg->bChaosFastRun ? re4t::cfg->fChaosRunSpeed : 1,
        movementRateShown.load(),
        re4t::cfg->bChaosEnabled && re4t::cfg->bChaosFastFire ? re4t::cfg->fChaosFireSpeed : 1,
        re4t::cfg->bChaosEnabled && re4t::cfg->bChaosEnemySpeed ? re4t::cfg->fChaosEnemySpeed : 1,
        enemySpeedCount.load(),flyingCount.load());
    auto* draw=ImGui::GetForegroundDrawList();
    const std::string extra=DirectorOverlay();
    const std::string full=std::string(text)+(extra.empty() ? "" : "\n"+extra);
    const ImVec2 size=ImGui::CalcTextSize(full.c_str());
    draw->AddRectFilled(ImVec2(14,62), ImVec2(26+size.x,76+size.y), IM_COL32(0,0,0,175), 5);
    draw->AddText(ImVec2(20,68), IM_COL32(255,220,80,255), full.c_str());
}
}
