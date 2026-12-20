/*
 * Physics test mode, for comparing dethrace with the Carmageddon 1 mount for s&box (Wreckageddon Classic), as rec2's
 * phys-harness branch does for Carmageddon 2. Built only with DETHRACE_PHYSTEST; nothing runs unless --phystest is
 * given.
 *
 * Script (one race and one car a run; any number of scenarios, run in order):
 *   race <index or name>         the race: an index into RACES.TXT's list, or its name (CITYA1)
 *   car <file>                   the player's car (BLKEAGLE.TXT)
 *   frame_ms <ms>                the fixed clock's frame (default 20)
 *   settle <s>                   time after the race starts before the first scenario (default 2)
 *   scenario <name>
 *     pos <x> <y> <z>            world position, world units; y is where to look for the ground from
 *     grid                       or the race's grid place (and its yaw, unless yaw is given)
 *     ground <0|1>               1 (default): onto the nearest face above or below, as SetInitialPosition does
 *     lift <h>                   world units added to y after that
 *     yaw <degrees>              about +Y, as the race file's grid yaw (BrMatrix34PreRotateY)
 *     roll <degrees>             then about the car's own length (BrMatrix34PreRotateZ)
 *     speed <v>                  forward, the physics' units (metres a second; v as the car holds it)
 *     vel <x> <y> <z>            or a world velocity, the same units
 *     spin <x> <y> <z>           omega, car space, radians a second
 *     seed <n>                   srand(n) as the car's placed, and srand(n + 7919 k) at the start of the scenario's
 *                                k-th CrushAndDamageCar on the car (counting from 0), for the same chance crushes and
 *                                damage as the mount, whose effects don't share the game's rand()
 *     repair <0|1>               1 (default): TotallyRepairACar first
 *     time <s>                   how long it runs
 *     keys <t> <flags>           from t seconds: a accelerate, d decelerate, l left, r right, b handbrake, - nothing
 *     camera <x y z> <tx ty tz>  a fixed camera at x y z looking at tx ty tz (world units), for shots
 *     shot <t> <name>            the screen at t seconds, as <prefix>.<name>.bmp (3dfx mode)
 *   end
 *
 * Output: <prefix>.ticks.csv (the car after each 40 ms physics step), <prefix>.crush.csv (each CrushAndDamageCar on
 * it), <prefix>.log.txt (where each scenario put it), and the shots.
 */

#ifdef DETHRACE_PHYSTEST

#include "phystest.h"

#include "brender.h"
#include "pd/sys.h"
#include "car.h"
#include "crush.h"
#include "globvars.h"
#include "globvrkm.h"
#include "globvrpb.h"
#include "init.h"
#include "loading.h"
#include "netgame.h"
#include "newgame.h"
#include "opponent.h"
#include "raycast.h"
#include "sound.h"
#include "structur.h"
#include "utility.h"
#include "world.h"
#include "mainloop.h"
#include "graphics.h"
#include "racestrt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PT_MAX_SCENARIOS 64
#define PT_MAX_KEYS 32
#define PT_MAX_SHOTS 8

typedef struct {
    float t;
    unsigned flags;
} tPT_key;

typedef struct {
    float t;
    char name[64];
    int done;
} tPT_shot;

typedef struct {
    char name[64];
    br_vector3 pos;
    int at_grid;
    int ground;
    float lift;
    float yaw;
    int has_yaw;
    float roll;
    float speed;
    int has_vel;
    br_vector3 vel;
    br_vector3 spin;
    int has_seed;
    unsigned seed;
    int repair;
    float time;
    int count_keys;
    tPT_key keys[PT_MAX_KEYS];
    int has_camera;
    br_vector3 camera_pos;
    br_vector3 camera_target;
    int count_shots;
    tPT_shot shots[PT_MAX_SHOTS];
} tPT_scenario;

enum {
    kPT_acc = 1,
    kPT_dec = 2,
    kPT_left = 4,
    kPT_right = 8,
    kPT_brake = 16,
};

static int gPT_active;
static char gPT_out[512] = "phystest";
static char gPT_race[64];
static char gPT_car[64] = "BLKEAGLE.TXT";
static tU32 gPT_frame_ms = 20;
static float gPT_settle = 2.0f;
static tPT_scenario gPT_scenarios[PT_MAX_SCENARIOS];
static int gPT_count;

static int gPT_stepping;
static tU32 gPT_now;
static tU32 gPT_race_start;
static int gPT_current = -1;
static tU32 gPT_scenario_start;
static int gPT_frame;
static int gPT_last_tick_frame = -10;
static int gPT_pending;
static FILE* gPT_ticks;
static FILE* gPT_crush;
static FILE* gPT_log;
static FILE* gPT_probe;
static FILE* gPT_faces;
static FILE* gPT_shape;
static FILE* gPT_wobble;
static int gPT_shot_wanted = -1;
static int gPT_crush_count;
static int gPT_normalise_reset;
static int gPT_slide_reset;

#define PT_STAGE(name) \
    do { \
        if (gPT_log != NULL) { \
            fprintf(gPT_log, "stage %s\n", name); \
            fflush(gPT_log); \
        } \
    } while (0)

static unsigned PT_ParseFlags(const char* s) {
    unsigned flags = 0;

    for (; *s != '\0'; s++) {
        switch (*s) {
        case 'a': flags |= kPT_acc; break;
        case 'd': flags |= kPT_dec; break;
        case 'l': flags |= kPT_left; break;
        case 'r': flags |= kPT_right; break;
        case 'b': flags |= kPT_brake; break;
        default: break;
        }
    }
    return flags;
}

static int PT_LoadScript(const char* pPath) {
    FILE* f;
    char line[512];
    char word[64];
    tPT_scenario* s = NULL;

    f = fopen(pPath, "r");
    if (f == NULL) {
        fprintf(stderr, "PHYSTEST: can't read %s\n", pPath);
        return 0;
    }
    while (fgets(line, sizeof(line), f) != NULL) {
        char* p = line;
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '#' || *p == '\r' || *p == '\n' || *p == '\0') {
            continue;
        }
        if (sscanf(p, "%63s", word) != 1) {
            continue;
        }
        p += strlen(word);
        if (strcmp(word, "race") == 0) {
            sscanf(p, "%63s", gPT_race);
        } else if (strcmp(word, "car") == 0) {
            sscanf(p, "%63s", gPT_car);
        } else if (strcmp(word, "frame_ms") == 0) {
            sscanf(p, "%u", &gPT_frame_ms);
        } else if (strcmp(word, "settle") == 0) {
            sscanf(p, "%f", &gPT_settle);
        } else if (strcmp(word, "scenario") == 0 && gPT_count < PT_MAX_SCENARIOS) {
            s = &gPT_scenarios[gPT_count++];
            memset(s, 0, sizeof(*s));
            s->ground = 1;
            s->repair = 1;
            s->time = 3.0f;
            sscanf(p, "%63s", s->name);
        } else if (s == NULL) {
            continue;
        } else if (strcmp(word, "pos") == 0) {
            sscanf(p, "%f %f %f", &s->pos.v[0], &s->pos.v[1], &s->pos.v[2]);
        } else if (strcmp(word, "grid") == 0) {
            s->at_grid = 1;
        } else if (strcmp(word, "ground") == 0) {
            sscanf(p, "%d", &s->ground);
        } else if (strcmp(word, "lift") == 0) {
            sscanf(p, "%f", &s->lift);
        } else if (strcmp(word, "yaw") == 0) {
            s->has_yaw = sscanf(p, "%f", &s->yaw) == 1;
        } else if (strcmp(word, "roll") == 0) {
            sscanf(p, "%f", &s->roll);
        } else if (strcmp(word, "speed") == 0) {
            sscanf(p, "%f", &s->speed);
        } else if (strcmp(word, "vel") == 0) {
            s->has_vel = sscanf(p, "%f %f %f", &s->vel.v[0], &s->vel.v[1], &s->vel.v[2]) == 3;
        } else if (strcmp(word, "spin") == 0) {
            sscanf(p, "%f %f %f", &s->spin.v[0], &s->spin.v[1], &s->spin.v[2]);
        } else if (strcmp(word, "seed") == 0) {
            s->has_seed = sscanf(p, "%u", &s->seed) == 1;
        } else if (strcmp(word, "repair") == 0) {
            sscanf(p, "%d", &s->repair);
        } else if (strcmp(word, "time") == 0) {
            sscanf(p, "%f", &s->time);
        } else if (strcmp(word, "keys") == 0 && s->count_keys < PT_MAX_KEYS) {
            char flags[32] = "";
            sscanf(p, "%f %31s", &s->keys[s->count_keys].t, flags);
            s->keys[s->count_keys].flags = PT_ParseFlags(flags);
            s->count_keys++;
        } else if (strcmp(word, "camera") == 0) {
            s->has_camera = sscanf(p, "%f %f %f %f %f %f", &s->camera_pos.v[0], &s->camera_pos.v[1], &s->camera_pos.v[2],
                                &s->camera_target.v[0], &s->camera_target.v[1], &s->camera_target.v[2])
                == 6;
        } else if (strcmp(word, "shot") == 0 && s->count_shots < PT_MAX_SHOTS) {
            sscanf(p, "%f %63s", &s->shots[s->count_shots].t, s->shots[s->count_shots].name);
            s->count_shots++;
        }
    }
    fclose(f);
    if (gPT_count == 0 || gPT_race[0] == '\0') {
        fprintf(stderr, "PHYSTEST: %s has no race or no scenarios\n", pPath);
        return 0;
    }
    return 1;
}

int PhysTest_ParseArgs(int* pIndex, int argc, char* argv[]) {
    int i = *pIndex;

    if (strcmp(argv[i], "--phystest") == 0 && i + 1 < argc) {
        gPT_active = PT_LoadScript(argv[i + 1]);
        *pIndex = i + 1;
        return 1;
    }
    if (strcmp(argv[i], "--physout") == 0 && i + 1 < argc) {
        strncpy(gPT_out, argv[i + 1], sizeof(gPT_out) - 1);
        *pIndex = i + 1;
        return 1;
    }
    return 0;
}

void PhysTest_Stage(const char* pName) {
    PT_STAGE(pName);
}

int PhysTest_Active(void) {
    return gPT_active;
}

int PhysTest_Clock(tU32* pNow) {
    if (!gPT_stepping) {
        return 0;
    }
    *pNow = gPT_now;
    return 1;
}

static FILE* PT_Open(const char* pSuffix) {
    char path[600];
    FILE* f;

    sprintf(path, "%s.%s", gPT_out, pSuffix);
    f = fopen(path, "w");
    if (f == NULL) {
        fprintf(stderr, "PHYSTEST: can't write %s\n", path);
    }
    return f;
}

static int PT_RaceIndex(void) {
    int i;
    char* end;
    long n;

    n = strtol(gPT_race, &end, 10);
    if (*end == '\0') {
        return (int)n;
    }
    for (i = 0; i < gNumber_of_races; i++) {
        if (_stricmp(gRace_list[i].name, gPT_race) == 0) {
            return i;
        }
    }
    fprintf(stderr, "PHYSTEST: no race %s\n", gPT_race);
    return 0;
}

static int PT_CarOwner(void) {
    int i;

    if (_stricmp(gBasic_car_names[0], gPT_car) == 0) {
        return 0;
    }
    for (i = 0; i < gNumber_of_racers; i++) {
        if (_stricmp(gOpponents[i].car_file_name, gPT_car) == 0) {
            return i;
        }
    }
    return 0;
}

/* DoGame's own order, without its screens: the player's car (as a new game loads it), the race, no opponents, the
 * player alone on the grid, then the race. */
/* Every registered material in address order: BRender's prepare sorts a model's faces by their material's address. */
static br_material* gPT_mats[4096];
static int gPT_nmats;

static br_uint_32 BR_CALLBACK PT_MaterialCB(br_material* pMat, void* pArg) {
    if (gPT_nmats < 4096) {
        gPT_mats[gPT_nmats++] = pMat;
    }
    return 0;
}

static int PT_PtrCompare(const void* p1, const void* p2) {
    uintptr_t a = (uintptr_t)*(br_material**)p1;
    uintptr_t b = (uintptr_t)*(br_material**)p2;
    return a < b ? -1 : a > b ? 1 : 0;
}

static void PT_DumpMaterials(void) {
    FILE* f;
    int i;

    f = PT_Open("materials.txt");
    if (f == NULL) {
        return;
    }
    gPT_nmats = 0;
    BrMaterialEnum(NULL, (br_material_enum_cbfn*)PT_MaterialCB, NULL);
    qsort(gPT_mats, gPT_nmats, sizeof(gPT_mats[0]), PT_PtrCompare);
    for (i = 0; i < gPT_nmats; i++) {
        fprintf(f, "%d %p %s\n", i, (void*)gPT_mats[i], gPT_mats[i]->identifier != NULL ? gPT_mats[i]->identifier : "(null)");
    }
    {
        extern br_material* gDefault_track_material;
        fprintf(f, "default %p gDefault_track_material\n", (void*)gDefault_track_material);
    }
    fclose(f);
}

void PhysTest_DoGame(void) {
    tRace_result result;

    gPT_ticks = PT_Open("ticks.csv");
    gPT_crush = PT_Open("crush.csv");
    gPT_log = PT_Open("log.txt");
    gPT_probe = PT_Open("probe.csv");
    gPT_faces = PT_Open("faces.csv");
    gPT_shape = PT_Open("shape.csv");
    gPT_wobble = PT_Open("wobble.csv");
    if (gPT_wobble != NULL) {
        fprintf(gPT_wobble, "scenario,t,kind,a,b,c\n");
    }
    if (gPT_shape != NULL) {
        fprintf(gPT_shape, "scenario,t,crush,i,x,y,z\n");
    }
    if (gPT_faces != NULL) {
        fprintf(gPT_faces, "scenario,t,start,i,mat,flags,nx,ny,nz,d,v0x,v0y,v0z,v1x,v1y,v1z,v2x,v2y,v2z\n");
    }
    if (gPT_probe != NULL) {
        fprintf(gPT_probe, "scenario,t,probe,d0,d1,d2,d3,w0x,w0y,w0z,w1x,w1y,w1z,w2x,w2y,w2z,w3x,w3y,w3z,m00,m01,m02,m10,m11,m12,m20,m21,m22,m30,m31,m32,wp2x,wp2y,wp2z\n");
    }
    if (gPT_ticks != NULL) {
        fprintf(gPT_ticks, "scenario,t,px,py,pz,vx,vy,vz,wx,wy,wz,rx,ry,rz,ux,uy,uz,fx,fy,fz,vcx,vcy,vcz,keys,curvature,gear,"
                           "revs,acc_force,brake_force,wheels_on_ground,oldd0,oldd1,oldd2,oldd3,"
                           "d0,d1,d2,d3,d4,d5,d6,d7,d8,d9,d10,d11,knackered,M,wheel_slip,material0,faces,f0nx,f0ny,f0nz,f0d,f0v0x,f0v0z,f1ny,f1d\n");
    }
    if (gPT_crush != NULL) {
        fprintf(gPT_crush, "scenario,t,other,px,py,pz,fx,fy,fz\n");
    }

    gNet_mode = eNet_mode_none;
    gProgram_state.frank_or_anniness = eFrankie;
    gProgram_state.skill_level = 1;
    /* No pratcam: the mount has none yet, and a hit on the player's car starts a pratcam sequence, which draws from
     * rand() before the damage does (NewPratcamSequence). */
    gProgram_state.prat_cam_on = 0;
    PT_STAGE("AboutToLoadFirstCar");
    AboutToLoadFirstCar();
    SwitchToRealResolution();
    PT_STAGE("LoadCar");
    LoadCar(gPT_car, eDriver_local_human, &gProgram_state.current_car, PT_CarOwner(),
        gProgram_state.player_name[0], &gOur_car_storage_space);
    SwitchToLoresMode();
    SetCarStorageTexturingLevel(&gOur_car_storage_space, GetCarTexturingLevel(), eCTL_full);
    PT_STAGE("InitGame");
    InitGame(PT_RaceIndex());

    gCar_to_view = &gProgram_state.current_car;
    gProgram_state.prog_status = eProg_game_ongoing;
    gCurrent_race.number_of_racers = 0;
    PT_STAGE("LoadRaceInfo");
    LoadRaceInfo(gProgram_state.current_race_index, &gCurrent_race);
    FillInRaceInfo(&gCurrent_race);
    DisposeRaceInfo(&gCurrent_race);
    gCurrent_race.number_of_racers = 1;
    gCurrent_race.opponent_list[0].index = -1;
    gCurrent_race.opponent_list[0].ranking = gProgram_state.rank;
    gCurrent_race.opponent_list[0].car_spec = &gProgram_state.current_car;
    PT_STAGE("InitRace");
    InitRace();
    PT_DumpMaterials();
    if (gPT_log != NULL) {
        int a;
        tCar_spec* car = &gProgram_state.current_car;
        fprintf(gPT_log, "actors %d principal %d\n", car->car_actor_count, car->principal_car_actor);
        for (a = 0; a < car->car_actor_count; a++) {
            fprintf(gPT_log, "actor %d %s min_distance_squared %g crush_points %d vertices %d\n", a,
                car->car_model_actors[a].actor->identifier ? car->car_model_actors[a].actor->identifier : "-",
                car->car_model_actors[a].min_distance_squared, car->car_model_actors[a].crush_data.number_of_crush_points,
                car->car_model_actors[a].actor->model ? car->car_model_actors[a].actor->model->nvertices : 0);
        }
    }
    PT_STAGE("SetInitialPositions");
    SetInitialPositions(&gCurrent_race);
    SwitchToRealResolution();
    PT_STAGE("InitOpponents");
    InitOpponents(&gCurrent_race);
    PT_STAGE("InitialiseCarsEtc");
    InitialiseCarsEtc(&gCurrent_race);
    PT_STAGE("SetInitialCopPositions");
    SetInitialCopPositions();
    PT_STAGE("InitSoundSources");
    InitSoundSources();
    InitLastDamageArrayEtc();
    gPT_active = 2;
    if (gPT_log != NULL) {
        fprintf(gPT_log, "race %d (%s), car %s, frame %u ms\n", gProgram_state.current_race_index,
            gRace_list[gProgram_state.current_race_index].name, gProgram_state.current_car.name, gPT_frame_ms);
        fflush(gPT_log);
    }
    PT_STAGE("result = DoRace");
    result = DoRace();
    (void)result;
    PhysTest_Finish();
}

static tPT_scenario* PT_Current(void) {
    return gPT_current >= 0 && gPT_current < gPT_count ? &gPT_scenarios[gPT_current] : NULL;
}

static float PT_Time(void) {
    return (float)(int)(gPT_now - gPT_scenario_start) / 1000.0f;
}

static void PT_Place(tCar_spec* pCar, tPT_scenario* pS) {
    br_actor* actor = pCar->car_master_actor;
    br_vector3 pos;
    br_vector3 forward;
    br_scalar above, below;
    br_model* above_model;
    br_model* below_model;
    int above_face, below_face;
    br_angle yaw;

    if (pS->repair) {
        TotallyRepairACar(pCar);
    }
    if (pS->at_grid) {
        pos = gCurrent_race.initial_position;
        if (!pS->has_yaw) {
            pS->yaw = gCurrent_race.initial_yaw;
        }
    } else {
        pos = pS->pos;
    }
    if (pS->ground) {
        FindBestY(&pos, gTrack_actor, 10.0f, &above, &below, &above_model, &below_model, &above_face, &below_face);
        if (above != 30000.0f) {
            pos.v[1] = above;
        } else if (below != -30000.0f) {
            pos.v[1] = below;
        }
    }
    pos.v[1] += pS->lift;
    yaw = BrDegreeToAngle(pS->yaw);
    BrMatrix34Identity(&actor->t.t.mat);
    BrVector3Copy(&actor->t.t.translate.t, &pos);
    BrMatrix34PreRotateY(&actor->t.t.mat, yaw);
    if (pS->roll != 0.0f) {
        BrMatrix34PreRotateZ(&actor->t.t.mat, BrDegreeToAngle(pS->roll));
    }
    /* InitialiseCar does the rest as the race's start does: still, no speed, no gear. */
    InitialiseCar(pCar);
    if (pS->has_vel) {
        pCar->v = pS->vel;
    } else {
        BrVector3Set(&forward, 0.0f, 0.0f, -pS->speed);
        BrMatrix34ApplyV(&pCar->v, &forward, &actor->t.t.mat);
    }
    pCar->omega = pS->spin;
    BrMatrix34TApplyV(&pCar->velocity_car_space, &pCar->v, &actor->t.t.mat);
    BrVector3InvScale(&pCar->velocity_car_space, &pCar->velocity_car_space, WORLD_SCALE * 1000.0f);
    if (pS->has_seed) {
        srand(pS->seed);
    }
    gPT_crush_count = 0;
    gPT_normalise_reset = 1;
    gPT_slide_reset = 1;
    /* The shared face list (gFace_list__car) starts again too: its fill level carries everything gathered since the
     * program started, and decides when it wraps. A new generation makes every car and non-car gather again. */
    {
        extern int gFace_count;
        extern int gFace_num__car;
        gFace_count = 0;
        gFace_num__car += 2;
    }
    /* And the screen wobbles: one started in the scenario before would run on by however many frames the placing took. */
    ClearWobbles();
    if (gPT_log != NULL) {
        /* Full precision (%.9g round-trips a float): the mount's runner places its car from these. */
        fprintf(gPT_log, "scenario %s: at %.9g %.9g %.9g yaw %.9g v %.9g %.9g %.9g M %.9g cmpos %.9g %.9g %.9g\n", pS->name,
            pos.v[0], pos.v[1], pos.v[2], pS->yaw, pCar->v.v[0], pCar->v.v[1], pCar->v.v[2], pCar->M,
            pCar->cmpos.v[0], pCar->cmpos.v[1], pCar->cmpos.v[2]);
        fflush(gPT_log);
    }
}

void PhysTest_Finish(void) {
    if (gPT_ticks != NULL) {
        fclose(gPT_ticks);
    }
    if (gPT_crush != NULL) {
        fclose(gPT_crush);
    }
    if (gPT_probe != NULL) {
        fclose(gPT_probe);
    }
    if (gPT_faces != NULL) {
        fclose(gPT_faces);
    }
    if (gPT_shape != NULL) {
        fclose(gPT_shape);
    }
    if (gPT_wobble != NULL) {
        fclose(gPT_wobble);
    }
    if (gPT_log != NULL) {
        extern size_t PhysTest_ArenaUsed(void);
        fprintf(gPT_log, "arena %llu of %llu bytes\n", (unsigned long long)PhysTest_ArenaUsed(), (unsigned long long)1 << 30);
        fprintf(gPT_log, "done\n");
        fclose(gPT_log);
    }
    exit(0);
}

/* At the top of each frame of MainGameLoop: the fixed clock on a frame, the race kept as it is (no timer, no
 * opponents or cops), and the scenarios in turn. */
void PhysTest_Frame(void) {
    tCar_spec* car = &gProgram_state.current_car;
    tPT_scenario* s;
    int cat;
    int i;

    if (gPT_active != 2) {
        return;
    }
    if (!gPT_stepping) {
        /* The race's clock from a whole physics step, so the frames fall on the steps the same way every run (the
         * mount's clock starts at 0). */
        tU32 race_time = GetTotalTime() - gRace_start;
        gPT_now = PDGetTotalTime() + (PHYSICS_STEP_TIME - race_time % PHYSICS_STEP_TIME) % PHYSICS_STEP_TIME;
        gPT_stepping = 1;
        gPT_race_start = gPT_now;
    }
    gPT_now += gPT_frame_ms;
    gPT_frame++;
    gFreeze_timer = 1;
    gCountdown = 0;
    gStop_opponents_moving = 1;

    if (gPT_current < 0) {
        for (cat = eVehicle_opponent; cat <= eVehicle_rozzer; cat++) {
            for (i = 0; i < GetCarCount(cat); i++) {
                tCar_spec* other = GetCarSpec(cat, i);
                if (other != NULL && other != car && !other->disabled) {
                    DisableCar(other);
                }
            }
        }
        if ((float)(int)(gPT_now - gPT_race_start) / 1000.0f < gPT_settle) {
            return;
        }
        gPT_current = 0;
        gPT_pending = 1;
    }
    s = PT_Current();
    if (!gPT_pending && PT_Time() >= s->time) {
        gPT_current++;
        if (PT_Current() == NULL) {
            PhysTest_Finish();
            return;
        }
        gPT_pending = 1;
    }
    /* Placed on a frame right after one with a physics step, as the mount's runner does. */
    if (gPT_pending && gPT_last_tick_frame == gPT_frame - 1) {
        gPT_pending = 0;
        gPT_scenario_start = gPT_now;
        PT_Place(car, PT_Current());
    }
    s = PT_Current();
    gPT_shot_wanted = -1;
    if (!gPT_pending && s != NULL) {
        for (i = 0; i < s->count_shots; i++) {
            if (!s->shots[i].done && PT_Time() + 0.0005f >= s->shots[i].t) {
                gPT_shot_wanted = i;
                break;
            }
        }
    }
}

/* At the end of PollCarControls: the scenario's keys on the player's car. */
void PhysTest_OverrideKeys(tCar_spec* pCar) {
    tPT_scenario* s = PT_Current();
    unsigned flags = 0;
    float t;
    int i;

    if (gPT_active != 2 || s == NULL || gPT_pending || pCar != &gProgram_state.current_car) {
        return;
    }
    t = PT_Time();
    for (i = 0; i < s->count_keys; i++) {
        if (t + 0.0005f >= s->keys[i].t) {
            flags = s->keys[i].flags;
        }
    }
    memset(&pCar->keys, 0, sizeof(pCar->keys));
    pCar->keys.acc = !!(flags & kPT_acc);
    pCar->keys.dec = !!(flags & kPT_dec);
    pCar->keys.left = !!(flags & kPT_left);
    pCar->keys.right = !!(flags & kPT_right);
    pCar->keys.brake = !!(flags & kPT_brake);
    pCar->joystick.left = -1;
    pCar->joystick.right = -1;
    pCar->joystick.acc = -1;
    pCar->joystick.dec = -1;
}

/* After PositionExternalCamera: the scenario's fixed camera, if it has one. */
void PhysTest_Camera(void) {
    tPT_scenario* s = PT_Current();
    br_matrix34 world;
    br_matrix34 parent;
    br_matrix34 inverse;
    br_vector3 back;
    br_vector3 up;
    br_vector3 right;

    if (gPT_active != 2 || s == NULL || gPT_pending || !s->has_camera || gCamera == NULL) {
        return;
    }
    BrVector3Sub(&back, &s->camera_pos, &s->camera_target);
    BrVector3Normalise(&back, &back);
    BrVector3Set(&up, 0.0f, 1.0f, 0.0f);
    BrVector3Cross(&right, &up, &back);
    BrVector3Normalise(&right, &right);
    BrVector3Cross(&up, &back, &right);
    BrMatrix34Identity(&world);
    world.m[0][0] = right.v[0];
    world.m[0][1] = right.v[1];
    world.m[0][2] = right.v[2];
    world.m[1][0] = up.v[0];
    world.m[1][1] = up.v[1];
    world.m[1][2] = up.v[2];
    world.m[2][0] = back.v[0];
    world.m[2][1] = back.v[1];
    world.m[2][2] = back.v[2];
    BrVector3Copy((br_vector3*)world.m[3], &s->camera_pos);
    BrActorToActorMatrix34(&parent, gCamera->parent, gUniverse_actor);
    BrMatrix34LPInverse(&inverse, &parent);
    BrMatrix34Mul(&gCamera->t.t.mat, &world, &inverse);
}

/* After each physics step of ApplyPhysicsToCars: the player's car as the step left it (its matrix's translation in
 * world units; v and omega as the physics holds them). */
void PhysTest_AfterPhysicsStep(void) {
    tCar_spec* car = &gProgram_state.current_car;
    tPT_scenario* s = PT_Current();
    br_matrix34* m;
    unsigned keys;
    int i;

    gPT_last_tick_frame = gPT_frame;
    if (gPT_active != 2 || gPT_pending || s == NULL || gPT_ticks == NULL) {
        return;
    }
    m = &car->car_master_actor->t.t.mat;
    keys = (car->keys.acc ? kPT_acc : 0) | (car->keys.dec ? kPT_dec : 0) | (car->keys.left ? kPT_left : 0)
        | (car->keys.right ? kPT_right : 0) | (car->keys.brake ? kPT_brake : 0);
    fprintf(gPT_ticks, "%s,%.3f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,"
                       "%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%u,%.6f,%d,%.2f,%.4f,%.4f,%d,"
                       "%.6f,%.6f,%.6f,%.6f",
        s->name, (float)(int)(gLast_mechanics_time + gRace_start - gPT_scenario_start) / 1000.0f,
        m->m[3][0] / WORLD_SCALE, m->m[3][1] / WORLD_SCALE, m->m[3][2] / WORLD_SCALE,
        car->v.v[0], car->v.v[1], car->v.v[2], car->omega.v[0], car->omega.v[1], car->omega.v[2],
        m->m[0][0], m->m[0][1], m->m[0][2], m->m[1][0], m->m[1][1], m->m[1][2], -m->m[2][0], -m->m[2][1], -m->m[2][2],
        car->velocity_car_space.v[0], car->velocity_car_space.v[1], car->velocity_car_space.v[2],
        keys, car->curvature, car->gear, car->revs, car->acc_force, car->brake_force, car->number_of_wheels_on_ground,
        car->oldd[0], car->oldd[1], car->oldd[2], car->oldd[3]);
    for (i = 0; i < 12; i++) {
        fprintf(gPT_ticks, ",%d", car->damage_units[i].damage_level);
    }
    fprintf(gPT_ticks, ",%d,%.5f,%d,%d,%d", car->knackered, car->M, car->wheel_slip, car->material_index[0],
        car->box_face_end - car->box_face_start);
    {
        /* The first two faces the car's box gathered (gFace_list__car), to tell which faces each side found. */
        extern tFace_ref gFace_list__car[150];
        tFace_ref* f0 = car->box_face_end > car->box_face_start ? &gFace_list__car[car->box_face_start] : NULL;
        tFace_ref* f1 = car->box_face_end > car->box_face_start + 1 ? &gFace_list__car[car->box_face_start + 1] : NULL;
        fprintf(gPT_ticks, ",%.7f,%.7f,%.7f,%.7f,%.6f,%.6f,%.7f,%.7f\n", f0 ? f0->normal.v[0] : 0.f, f0 ? f0->normal.v[1] : 0.f,
            f0 ? f0->normal.v[2] : 0.f, f0 ? f0->d : 0.f, f0 ? f0->v[0].v[0] : 0.f, f0 ? f0->v[0].v[2] : 0.f,
            f1 ? f1->normal.v[1] : 0.f, f1 ? f1->d : 0.f);
        /* Every face the car's box gathered, in order, to full precision. */
        if (gPT_faces != NULL) {
            for (i = car->box_face_start; i < car->box_face_end; i++) {
                tFace_ref* fr = &gFace_list__car[i];
                fprintf(gPT_faces, "%s,%.3f,%d,%d,%c,%d,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g\n",
                    s->name, (float)(int)(gLast_mechanics_time + gRace_start - gPT_scenario_start) / 1000.0f,
                    car->box_face_start, i - car->box_face_start,
                    fr->material != NULL && fr->material->identifier != NULL && fr->material->identifier[0] ? fr->material->identifier[0] : '-', fr->flags,
                    fr->normal.v[0], fr->normal.v[1], fr->normal.v[2], fr->d,
                    fr->v[0].v[0], fr->v[0].v[1], fr->v[0].v[2], fr->v[1].v[0], fr->v[1].v[1], fr->v[1].v[2],
                    fr->v[2].v[0], fr->v[2].v[1], fr->v[2].v[2]);
            }
        }
    }
}

/* Inside CalcForce, for the player's car: the wheels' distances and places at a named point (full precision). */
void PhysTest_Probe(tCar_spec* pCar, const char* pName, br_scalar* pD, br_vector3* pWheel_pos) {
    tPT_scenario* s = PT_Current();
    int i;

    if (gPT_active != 2 || gPT_pending || s == NULL || gPT_probe == NULL || pCar != &gProgram_state.current_car) {
        return;
    }
    fprintf(gPT_probe, "%s,%.3f,%s", s->name, (float)(int)(gLast_mechanics_time + PHYSICS_STEP_TIME + gRace_start - gPT_scenario_start) / 1000.0f, pName);
    for (i = 0; i < 4; i++) {
        fprintf(gPT_probe, ",%.9g", pD[i]);
    }
    for (i = 0; i < 4; i++) {
        fprintf(gPT_probe, ",%.9g,%.9g,%.9g", pWheel_pos[i].v[0], pWheel_pos[i].v[1], pWheel_pos[i].v[2]);
    }
    for (i = 0; i < 12; i++) {
        fprintf(gPT_probe, ",%.9g", pCar->car_master_actor->t.t.mat.m[i / 3][i % 3]);
    }
    fprintf(gPT_probe, ",%.9g,%.9g,%.9g\n", pCar->wpos[2].v[0], pCar->wpos[2].v[1], pCar->wpos[2].v[2]);
}

/* ResetOldmat's count of steps to the matrices' squaring up starts again with each scenario. */
int PhysTest_TakeNormaliseReset(void) {
    int reset = gPT_normalise_reset;

    gPT_normalise_reset = 0;
    return reset;
}

/* CalcForce's slide_dist (a static shared by every car) starts again with each scenario too. */
int PhysTest_TakeSlideReset(void) {
    int reset = gPT_slide_reset;

    gPT_slide_reset = 0;
    return reset;
}

/* At the start of CrushAndDamageCar, for the player's car. */
void PhysTest_Crush(tCar_spec* pCar, br_vector3* pPosition, br_vector3* pForce_car_space, tCar_spec* pCar2) {
    tPT_scenario* s = PT_Current();

    if (gPT_active != 2 || gPT_pending || s == NULL || gPT_crush == NULL || pCar != &gProgram_state.current_car) {
        return;
    }
    /* The game's effects and sounds draw from the same rand() as the crush and damage, and the mount's don't: with a
     * seed, each crush starts from its own (the seed plus 7919 times its number), on both sides alike. */
    if (s->has_seed) {
        srand(s->seed + 7919u * (unsigned)gPT_crush_count);
    }
    /* The shape the crush starts from: the box's z range (i -1), the extra points (i -2 on), the body's vertices. */
    if (gPT_shape != NULL) {
        br_model* model = pCar->car_model_actors[pCar->principal_car_actor].actor->model;
        int i;
        fprintf(gPT_shape, "%s,%.3f,%d,-1,%.9g,%.9g,0\n", s->name, PT_Time(), gPT_crush_count, pCar->bounds[1].min.v[2], pCar->bounds[1].max.v[2]);
        for (i = 0; i < pCar->extra_point_num; i++) {
            fprintf(gPT_shape, "%s,%.3f,%d,%d,%.9g,%.9g,%.9g\n", s->name, PT_Time(), gPT_crush_count, -2 - i,
                pCar->extra_points[i].v[0], pCar->extra_points[i].v[1], pCar->extra_points[i].v[2]);
        }
        for (i = 0; i < model->nvertices; i++) {
            fprintf(gPT_shape, "%s,%.3f,%d,%d,%.9g,%.9g,%.9g\n", s->name, PT_Time(), gPT_crush_count, i,
                model->vertices[i].p.v[0], model->vertices[i].p.v[1], model->vertices[i].p.v[2]);
        }
    }
    gPT_crush_count++;
    fprintf(gPT_crush, "%s,%.3f,%d,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f\n", s->name, PT_Time(), pCar2 != NULL,
        pPosition != NULL ? pPosition->v[0] : 0.0f, pPosition != NULL ? pPosition->v[1] : 0.0f,
        pPosition != NULL ? pPosition->v[2] : 0.0f, pForce_car_space->v[0], pForce_car_space->v[1], pForce_car_space->v[2]);
}

/* CrushModelPoint on the player's principal model: the point, the energy after the wibble, the total, the point's
 * movement, the bend factors and where the point ended up; into shape.csv (i -10). */
void PhysTest_CrushPoint(tCar_spec* pCar, int pPoint, br_vector3* pEnergy, br_scalar pTotal, br_vector3* pMovement, br_vector3* pBend, br_vector3* pTarget) {
    tPT_scenario* s = PT_Current();

    if (gPT_active != 2 || gPT_pending || s == NULL || gPT_shape == NULL || pCar != &gProgram_state.current_car) {
        return;
    }
    fprintf(gPT_shape, "%s,%.3f,%d,-10,%d,%.9g,0\n", s->name, PT_Time(), gPT_crush_count - 1, pPoint, pTotal);
    fprintf(gPT_shape, "%s,%.3f,%d,-11,%.9g,%.9g,%.9g\n", s->name, PT_Time(), gPT_crush_count - 1, pEnergy->v[0], pEnergy->v[1], pEnergy->v[2]);
    fprintf(gPT_shape, "%s,%.3f,%d,-12,%.9g,%.9g,%.9g\n", s->name, PT_Time(), gPT_crush_count - 1, pMovement->v[0], pMovement->v[1], pMovement->v[2]);
    fprintf(gPT_shape, "%s,%.3f,%d,-13,%.9g,%.9g,%.9g\n", s->name, PT_Time(), gPT_crush_count - 1, pBend->v[0], pBend->v[1], pBend->v[2]);
    fprintf(gPT_shape, "%s,%.3f,%d,-14,%.9g,%.9g,%.9g\n", s->name, PT_Time(), gPT_crush_count - 1, pTarget->v[0], pTarget->v[1], pTarget->v[2]);
}

/* The screen wobble: each NewScreenWobble's amounts ("new"), and each frame's gScreen_wobble_x and _y while one runs. */
void PhysTest_Wobble(const char* pKind, double pA, double pB, double pC) {
    tPT_scenario* s = PT_Current();

    if (gPT_active != 2 || gPT_pending || s == NULL || gPT_wobble == NULL) {
        return;
    }
    fprintf(gPT_wobble, "%s,%.3f,%s,%.9g,%.9g,%.9g\n", s->name, PT_Time(), pKind, pA, pB, pC);
}

/* DoDamage's roll for the player's car (single player): the system, the energy, the nastiness, whether it hurt. */
void PhysTest_Damage(tCar_spec* pCar, int pType, float pMagnitude, float pNastiness, int pRoll) {
    tPT_scenario* s = PT_Current();

    if (gPT_active != 2 || gPT_pending || s == NULL || gPT_crush == NULL || pCar != &gProgram_state.current_car) {
        return;
    }
    fprintf(gPT_crush, "%s,%.3f,damage,%d,%.6f,%.6f,%d,%d,0\n", s->name, PT_Time(), pType, pMagnitude, pNastiness,
        (int)(pNastiness * pMagnitude * 1500.0f), pRoll);
}

/* Before the window's buffers swap (the 3dfx renderer's frame drawn): the shot this frame wants, if any, from the
 * OpenGL back buffer, as a 24-bit BMP. */
void PhysTest_BeforeSwap(void (*pRead_pixels)(int pWidth, int pHeight, unsigned char* pRgb), int pWidth, int pHeight) {
    tPT_scenario* s = PT_Current();
    char path[700];
    unsigned char* rgb;
    FILE* f;
    int row_bytes;
    int y;
    int x;
    unsigned char header[54];
    int size;

    if (gPT_active != 2 || s == NULL || gPT_shot_wanted < 0 || pRead_pixels == NULL) {
        return;
    }
    s->shots[gPT_shot_wanted].done = 1;
    rgb = malloc((size_t)pWidth * pHeight * 3);
    if (rgb == NULL) {
        return;
    }
    pRead_pixels(pWidth, pHeight, rgb);
    sprintf(path, "%s.%s.bmp", gPT_out, s->shots[gPT_shot_wanted].name);
    gPT_shot_wanted = -1;
    f = fopen(path, "wb");
    if (f == NULL) {
        free(rgb);
        return;
    }
    row_bytes = (pWidth * 3 + 3) & ~3;
    size = 54 + row_bytes * pHeight;
    memset(header, 0, sizeof(header));
    header[0] = 'B';
    header[1] = 'M';
    memcpy(header + 2, &size, 4);
    header[10] = 54;
    header[14] = 40;
    memcpy(header + 18, &pWidth, 4);
    memcpy(header + 22, &pHeight, 4);
    header[26] = 1;
    header[28] = 24;
    fwrite(header, 1, 54, f);
    /* GL's rows run bottom up, as a BMP's do; BMP wants BGR. */
    for (y = 0; y < pHeight; y++) {
        unsigned char* row = rgb + (size_t)y * pWidth * 3;
        unsigned char pad[3] = { 0, 0, 0 };
        for (x = 0; x < pWidth; x++) {
            unsigned char bgr[3] = { row[x * 3 + 2], row[x * 3 + 1], row[x * 3] };
            fwrite(bgr, 1, 3, f);
        }
        fwrite(pad, 1, row_bytes - pWidth * 3, f);
    }
    fclose(f);
    free(rgb);
    if (gPT_log != NULL) {
        fprintf(gPT_log, "shot %s\n", path);
        fflush(gPT_log);
    }
}

#endif
