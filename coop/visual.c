#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "visual.h"

#define MODEL "coop_cat_db.igb"
#define HAT "coop_hat.igb"

typedef void *(__thiscall *ObjectGetter)(void *);
typedef void *(__thiscall *FindNamed)(void *, const char *);
typedef int (__thiscall *FindIndex)(void *, const char *);
typedef void *(__cdecl *NewObject)(void);
typedef void *(__cdecl *NewAnimSet)(void *);
typedef void (__cdecl *Reference)(const void *);
typedef void (__thiscall *SetObject)(void *, void *);
typedef void (__thiscall *SetIndex)(void *, int);
typedef void (__thiscall *SetChild)(void *, unsigned int);
typedef _Bool (__thiscall *GetBit)(void *, unsigned int);
typedef int (__thiscall *EditChild)(void *, void *);
typedef _Bool (__thiscall *SetAnimation)(void *, const char *);
typedef _Bool (__thiscall *SetupDatabase)(void *, const char *, const char *const *);
typedef void **(__thiscall *GetDatabase)(void *, void **);
typedef void **(__cdecl *SceneLoader)(void **, const char *);
typedef void **(__cdecl *SceneFinder)(void **, void *);
typedef Matrix *(__thiscall *GetMatrix)(void *);
typedef void (__thiscall *SetMatrix)(void *, const Matrix *);
typedef void (__thiscall *HandMatrix)(void *, Matrix *);
typedef void *(__thiscall *FindState)(void *, void *);
typedef int64_t (__thiscall *GetTime)(void *);
typedef void (__thiscall *SetTime)(void *, int64_t);
typedef void (__thiscall *SetScale)(void *, float);
typedef float (__thiscall *GetRatio)(void *);
typedef int (__thiscall *GetCount)(void *);
typedef void *(__thiscall *GetEntry)(void *, int);
typedef const char *(__thiscall *GetName)(void *);

enum {
    CAT_STATE = 0x60, CAT_STATE_RESTART = 18,
    CAT_ACTOR = 0xd8, CAT_UMBRELLA_ACTOR = 0xfc,
    CAT_UMBRELLA_DATABASE = 0x100, CAT_UMBRELLA_INDEX = 0x108,
    CAT_TRANSFORM = 0x1fc, CAT_VISIBILITY = 0x200,
};

static const char *const umbrella_animations[] = { "close", "open", "close", "fall", "fallidle" };
static const int64_t time_bound = INT64_C(120000000000);

static struct {
    NewAnimSet new_anim_set;
    SetupDatabase setup_database;
    GetDatabase get_database;
    const char *const *animations;
    ObjectGetter get_subgraph, get_appearances, get_first, get_appearance, get_skin, get_combiner, get_mask;
    FindNamed get_skeleton, find_animation;
    FindState find_state;
    NewObject new_actor, new_combiner, new_transform, new_appearance, new_switch, new_selector;
    SetObject configure_actor, configure_combiner, configure_appearance, set_appearance, set_database, attach_graph;
    SetChild show_child, hide_child;
    GetBit get_bit;
    FindIndex find_bone;
    SetIndex set_bone;
    SetAnimation set_animation;
    GetTime get_duration, get_clip_time, get_cycle_time, get_bias, get_start;
    SetTime set_clip_time, set_bias;
    SetScale set_time_scale;
    GetRatio get_blend;
    ObjectGetter get_states, get_state_clip;
    GetCount get_state_count;
    GetEntry get_state_entry;
    GetName get_name;
    GetMatrix get_matrix;
    SetMatrix set_matrix;
    HandMatrix hand_matrix;
    EditChild append_child, append_switch_child, remove_child;
    Reference ref, release;
    void (*log)(const char *);
    _Bool enabled, peer, debug;
} api;

static struct {
    SceneLoader load_info;
    SceneFinder find_scene;
    ObjectGetter get_graph;
} hat;

static void *parent, *transform, *replica_body, *replica_umbrella, *body_switch, *umbrella_switch;
static _Bool failed;
static uint32_t previous_body, previous_umbrella, previous_epoch, previous_flags;
static void *source_cat, *source_state;
static int64_t source_start;
static uint32_t source_body, source_epoch;

static void *field(void *object, unsigned int offset)
{
    return *(void **)((char *)object + offset);
}

static unsigned int int_field(void *object, unsigned int offset)
{
    return *(unsigned int *)((char *)object + offset);
}

void visual_init(HMODULE game, HMODULE engine, HMODULE core, void (*log)(const char *))
{
    if (GetFileAttributesA("Data\\" MODEL) == INVALID_FILE_ATTRIBUTES) return;
    HMODULE sg = GetModuleHandleA("libigsg.dll");
    if (!sg) return;
    api.log = log;

#define RESOLVE(module, field, type, symbol) \
    if (!(api.field = (type)GetProcAddress(module, symbol))) { \
        log("visual: missing " symbol "\r\n"); return; \
    }
    RESOLVE(engine, get_subgraph, ObjectGetter, "?getSubGraph@GameLevel@Desi@@QBEPAVigAttrSet@Sg@Gap@@XZ")
    RESOLVE(engine, new_anim_set, NewAnimSet, "?_instantiateFromPool@AnimSet2@Desi@@SAPAV12@PAVigMemoryPool@Core@Gap@@@Z")
    RESOLVE(engine, setup_database, SetupDatabase, "?SetupDatabase@AnimSet2@Desi@@QAE_NPBDPAPBD@Z")
    RESOLVE(engine, get_database, GetDatabase, "?GetAnimationDatabase@AnimSet2@Desi@@QAE?AV?$igSmartPointer@VigAnimationDatabase@Sg@Gap@@@Gap@@XZ")
    RESOLVE(core, ref, Reference, "?ref@igObject@Core@Gap@@SAXPBV123@@Z")
    RESOLVE(core, release, Reference, "?release@igObject@Core@Gap@@SAXPBV123@@Z")
    RESOLVE(core, get_name, GetName, "?getName@igNamedObject@Core@Gap@@QBEPBDXZ")
    RESOLVE(sg, get_appearances, ObjectGetter, "?getAppearanceList@igAnimationDatabase@Sg@Gap@@QBEPAVigAppearanceList@23@XZ")
    RESOLVE(sg, get_first, ObjectGetter, "?getFirst@?$igTObjectList@VigAppearance@Sg@Gap@@@Core@Gap@@QBEPAVigAppearance@Sg@3@XZ")
    RESOLVE(sg, get_skeleton, FindNamed, "?getSkeleton@igAnimationDatabase@Sg@Gap@@QBEPAVigSkeleton@23@PBD@Z")
    RESOLVE(sg, get_appearance, ObjectGetter, "?getAppearance@igActor@Sg@Gap@@QAEPAVigAppearance@23@XZ")
    RESOLVE(sg, get_skin, ObjectGetter, "?getSkin@igAppearance@Sg@Gap@@QAEPAVigSkin@23@XZ")
    RESOLVE(sg, get_combiner, ObjectGetter, "?getCombiner@igActor@Sg@Gap@@QAEPAVigAnimationCombiner@23@XZ")
    RESOLVE(sg, get_mask, ObjectGetter, "?getChildMask@igSwitch@Sg@Gap@@QBEPAVigBitMask@23@XZ")
    RESOLVE(sg, get_bit, GetBit, "?getBit@igBitMask@Sg@Gap@@QBE_NI@Z")
    RESOLVE(sg, new_actor, NewObject, "?_instantiate@igActor@Sg@Gap@@SAPAV123@XZ")
    RESOLVE(sg, new_combiner, NewObject, "?_instantiate@igAnimationCombiner@Sg@Gap@@SAPAV123@XZ")
    RESOLVE(sg, new_transform, NewObject, "?_instantiate@igTransform@Sg@Gap@@SAPAV123@XZ")
    RESOLVE(sg, new_appearance, NewObject, "?_instantiate@igAppearance@Sg@Gap@@SAPAV123@XZ")
    RESOLVE(sg, new_switch, NewObject, "?_instantiate@igSwitch@Sg@Gap@@SAPAV123@XZ")
    RESOLVE(sg, new_selector, NewObject, "?_instantiate@igModelViewMatrixBoneSelect@Sg@Gap@@SAPAV123@XZ")
    RESOLVE(sg, configure_actor, SetObject, "?configure@igActor@Sg@Gap@@QAEXPAVigAnimationSystem@23@@Z")
    RESOLVE(sg, configure_combiner, SetObject, "?configure@igAnimationCombiner@Sg@Gap@@QAEXPAVigAnimationHierarchy@23@@Z")
    RESOLVE(sg, configure_appearance, SetObject, "?configure@igAppearance@Sg@Gap@@QAEXPAVigSkin@23@@Z")
    RESOLVE(sg, set_appearance, SetObject, "?setAppearance@igActor@Sg@Gap@@QAEXPAVigAppearance@23@@Z")
    RESOLVE(sg, set_database, SetObject, "?setAnimationDatabase@igActor@Sg@Gap@@QAEXPAVigAnimationDatabase@23@@Z")
    RESOLVE(sg, attach_graph, SetObject, "?attachGraph@igAppearance@Sg@Gap@@QAEXPAVigModelViewMatrixBoneSelect@23@@Z")
    RESOLVE(sg, find_bone, FindIndex, "?findBoneIndex@igSkeleton@Sg@Gap@@UBEHPBD@Z")
    RESOLVE(sg, set_bone, SetIndex, "?setMatrixIndex@igModelViewMatrixBoneSelect@Sg@Gap@@QAEXH@Z")
    RESOLVE(sg, set_animation, SetAnimation, "?setAnimation@igActor@Sg@Gap@@QAE_NPBD@Z")
    RESOLVE(sg, find_animation, FindNamed, "?getAnimation@igActor@Sg@Gap@@QAEPAVigAnimation@23@PBD@Z")
    RESOLVE(sg, find_state, FindState, "?getAnimationState@igAnimationCombiner@Sg@Gap@@QAEPAVigAnimationState@23@PAVigAnimation@23@@Z")
    RESOLVE(sg, get_states, ObjectGetter, "?getAnimationStateList@igAnimationCombiner@Sg@Gap@@QAEPAVigAnimationStateList@23@XZ")
    RESOLVE(sg, get_state_count, GetCount, "?getCurrentAnimationCount@igAnimationCombiner@Sg@Gap@@QAEHXZ")
    RESOLVE(sg, get_state_entry, GetEntry, "?get@?$igTObjectList@VigAnimationState@Sg@Gap@@@Core@Gap@@QBEPAVigAnimationState@Sg@3@H@Z")
    RESOLVE(sg, get_state_clip, ObjectGetter, "?getAnimation@igAnimationState@Sg@Gap@@QBEPAVigAnimation@23@XZ")
    RESOLVE(sg, get_duration, GetTime, "?getDuration@igAnimation@Sg@Gap@@QBE_JXZ")
    RESOLVE(sg, get_clip_time, GetTime, "?getLocalTime@igAnimationState@Sg@Gap@@QBE_JXZ")
    RESOLVE(sg, get_cycle_time, GetTime, "?getCachedCycleTime@igAnimationState@Sg@Gap@@QBE_JXZ")
    RESOLVE(sg, get_bias, GetTime, "?getTimeBias@igAnimationState@Sg@Gap@@QBE_JXZ")
    RESOLVE(sg, get_start, GetTime, "?getAnimationStartTime@igAnimationState@Sg@Gap@@QBE_JXZ")
    RESOLVE(sg, set_clip_time, SetTime, "?setLocalTime@igAnimationState@Sg@Gap@@QAEX_J@Z")
    RESOLVE(sg, set_bias, SetTime, "?setTimeBias@igAnimationState@Sg@Gap@@QAEX_J@Z")
    RESOLVE(sg, set_time_scale, SetScale, "?setTimeScale@igAnimationState@Sg@Gap@@QAEXM@Z")
    RESOLVE(sg, get_blend, GetRatio, "?getCurrentBlendRatio@igAnimationState@Sg@Gap@@QBEMXZ")
    RESOLVE(sg, get_matrix, GetMatrix, "?getMatrix@igTransform@Sg@Gap@@QAEPAVigMatrix44f@Math@3@XZ")
    RESOLVE(sg, set_matrix, SetMatrix, "?setMatrix@igTransform@Sg@Gap@@UAEXPBVigMatrix44f@Math@3@@Z")
    RESOLVE(sg, append_child, EditChild, "?appendChild@igGroup@Sg@Gap@@QAEHPAVigNode@23@@Z")
    RESOLVE(sg, append_switch_child, EditChild, "?appendChild@igSwitch@Sg@Gap@@QAEHPAVigNode@23@@Z")
    RESOLVE(sg, show_child, SetChild, "?activateChild@igSwitch@Sg@Gap@@QAEXI@Z")
    RESOLVE(sg, hide_child, SetChild, "?deactivateChild@igSwitch@Sg@Gap@@QAEXI@Z")
    RESOLVE(sg, remove_child, EditChild, "?removeChild@igGroup@Sg@Gap@@QAEHPAVigNode@23@@Z")
#undef RESOLVE

    if (GetFileAttributesA("Data\\" HAT) != INVALID_FILE_ATTRIBUTES) {
        hat.load_info = (SceneLoader)((char *)game + 0x864f0);
        hat.find_scene = (SceneFinder)((char *)game + 0x86470);
        hat.get_graph = (ObjectGetter)GetProcAddress(sg, "?getSceneGraph@igSceneInfo@Sg@Gap@@QBEPAVigNode@23@XZ");
    }

    /* Stock SetupAnimation uses this list to populate the Cat's database. */
    api.animations = (const char *const *)((char *)game + 0x2041c8);
    api.hand_matrix = (HandMatrix)((char *)game + 0x82dd0);
    api.peer = pose_init();
    api.debug = GetFileAttributesA("Z:\\coop-pair\\pose-trace") != INVALID_FILE_ATTRIBUTES;
    api.enabled = 1;
    log(api.peer ? "visual: waiting for peer pose\r\n" : "visual: blue Cat preview enabled\r\n");
}

static void detach(void)
{
    if (!parent) return;
    api.remove_child(parent, transform);
    api.release(transform);
    api.release(parent);
    transform = parent = NULL;
    replica_body = replica_umbrella = body_switch = umbrella_switch = NULL;
}

void visual_leave(void)
{
    detach();
    source_cat = NULL;
}

static void attach_hat(void *appearance, void *skeleton)
{
    if (!hat.get_graph) return;
    int bone = api.find_bone(skeleton, "CITH:Umbrella-#Attach(1)");
    if (bone < 0) return;

    void *info = NULL, *scene = NULL, *selector = NULL;
    hat.load_info(&info, HAT);
    if (info) hat.find_scene(&scene, info);
    if (scene) {
        void *graph = hat.get_graph(scene);
        if (graph && (selector = api.new_selector())) {
            api.set_bone(selector, bone);
            if (api.append_child(selector, graph) >= 0) api.attach_graph(appearance, selector);
        }
    }
    api.release(selector);
    api.release(scene);
    api.release(info);
}

static void attach_umbrella(void *cat, void *appearance, void *skeleton)
{
    void *native_actor = field(cat, CAT_UMBRELLA_ACTOR);
    void *db = field(cat, CAT_UMBRELLA_DATABASE);
    int bone = api.find_bone(skeleton, "CITH:Umbrella-#Attach(0)");
    void *umbrella_skeleton = db ? api.get_skeleton(db, "skel") : NULL;
    void *umbrella_appearance = native_actor ? api.get_appearance(native_actor) : NULL;
    if (bone < 0 || !umbrella_skeleton || !umbrella_appearance) return;

    void *actor = api.new_actor();
    void *combiner = api.new_combiner();
    void *selector = api.new_selector();
    void *mount = api.new_transform();
    void *visibility = api.new_switch();
    if (actor && combiner && selector && mount && visibility) {
        Matrix hand = {{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1}};
        /* Stock SetupAnimation mounts a separate umbrella actor on this bone. */
        api.hand_matrix(cat, &hand);
        api.set_matrix(mount, &hand);
        api.set_bone(selector, bone);
        api.configure_combiner(combiner, umbrella_skeleton);
        api.configure_actor(actor, combiner);
        api.set_appearance(actor, umbrella_appearance);
        api.set_database(actor, db);
        if (api.set_animation(actor, "close") && api.append_child(mount, actor) >= 0 &&
            api.append_switch_child(visibility, mount) >= 0 && api.append_child(selector, visibility) >= 0) {
            api.attach_graph(appearance, selector);
            replica_umbrella = actor;
            umbrella_switch = visibility;
            api.hide_child(visibility, 0);
        }
    }
    api.release(visibility);
    api.release(mount);
    api.release(selector);
    api.release(combiner);
    api.release(actor);
}

static void *new_visual(void *cat)
{
    void *anim_set = api.new_anim_set(NULL);
    void *db = NULL, *combiner = NULL, *actor = NULL, *node = NULL, *appearance = NULL, *visibility = NULL;
    if (!anim_set || !api.setup_database(anim_set, MODEL, api.animations)) goto done;
    api.get_database(anim_set, &db);
    if (!db) goto done;

    void *skeleton = api.get_skeleton(db, "skel");
    void *appearances = api.get_appearances(db);
    /* getFirst assumes the stock list has backing storage. */
    void *stock_appearance = appearances && field(appearances, 0x14) ? api.get_first(appearances) : NULL;
    void *skin = stock_appearance ? api.get_skin(stock_appearance) : NULL;
    if (!skeleton || !skin) goto done;

    appearance = api.new_appearance();
    combiner = api.new_combiner();
    actor = api.new_actor();
    visibility = api.new_switch();
    if (!appearance || !combiner || !actor || !visibility) goto done;
    api.configure_appearance(appearance, skin);
    api.configure_combiner(combiner, skeleton);
    api.configure_actor(actor, combiner);
    api.set_appearance(actor, appearance);
    api.set_database(actor, db);
    if (!api.set_animation(actor, "idle") || api.append_switch_child(visibility, actor) < 0) goto done;
    attach_hat(appearance, skeleton);

    node = api.new_transform();
    if (node && api.append_child(node, visibility) < 0) {
        api.release(node);
        node = NULL;
    }
    if (node) {
        attach_umbrella(cat, appearance, skeleton);
        replica_body = actor;
        body_switch = visibility;
        previous_body = previous_umbrella = previous_flags = UINT32_MAX;
    }
done:
    api.release(visibility);
    api.release(appearance);
    api.release(actor);
    api.release(combiner);
    api.release(db);
    api.release(anim_set);
    return node;
}

static void *clip_state(void *actor, const char *name, int64_t *duration)
{
    void *combiner = actor ? api.get_combiner(actor) : NULL;
    void *clip = combiner ? api.find_animation(actor, name) : NULL;
    if (!clip) return NULL;
    *duration = api.get_duration(clip);
    return *duration > 0 && *duration <= time_bound ? api.find_state(combiner, clip) : NULL;
}

static _Bool body_loops(uint32_t body)
{
    /* Only steady motion and held actions wrap; one-shots keep their end frame. */
    const uint32_t looping = (1u << 0) | (1u << 2) | (1u << 3) | (1u << 5) | (1u << 6) |
                             (1u << 7) | (1u << 11) | (1u << 15) | (1u << 16) | (1u << 20) | (1u << 21);
    return (looping >> body) & 1u;
}

static int64_t phase_time(void *state, int64_t duration, _Bool loops)
{
    int64_t time = api.get_clip_time(state);
    if (loops && time > duration) time = api.get_cycle_time(state);
    if (time < 0) return 0;
    return time > duration ? duration : time;
}

static uint32_t sample_phase(void *state, int64_t duration, _Bool loops)
{
    if (!state) return CAT_PHASE_UNKNOWN;
    return (uint32_t)((double)phase_time(state, duration, loops) / (double)duration * CAT_PHASE_END);
}

static _Bool same_name(const char *first, const char *second)
{
    if (!first || !second) return 0;
    while (*first && *first == *second) { ++first; ++second; }
    return *first == *second;
}

static void *visible_body_clip(void *actor, uint32_t *index, int64_t *duration)
{
    void *combiner = actor ? api.get_combiner(actor) : NULL;
    void *states = combiner ? api.get_states(combiner) : NULL;
    if (!states) return NULL;
    int total = api.get_state_count(combiner);
    if (total < 1 || total > 32) return NULL;
    void *best = NULL;
    float best_ratio = -1;
    int64_t best_start = INT64_MIN;
    for (int i = 0; i < total; ++i) {
        void *state = api.get_state_entry(states, i);
        if (!state) continue;
        float ratio = api.get_blend(state);
        int64_t start = api.get_start(state);
        if (!(ratio >= 0 && ratio < 2)) continue;
        if (ratio > 1) ratio = 1;
        if (ratio < best_ratio || (ratio == best_ratio && start <= best_start)) continue;
        void *clip = api.get_state_clip(state);
        const char *name = clip ? api.get_name(clip) : NULL;
        for (unsigned int id = 0; name && id < CAT_BODY_CLIP_COUNT; ++id) {
            if (!same_name(name, api.animations[id])) continue;
            int64_t length = api.get_duration(clip);
            if (length <= 0 || length > time_bound) break;
            best = state;
            best_ratio = ratio;
            best_start = start;
            *index = id;
            *duration = length;
            break;
        }
    }
    return best;
}

static void log_projection(const char *prefix, const CatLook *look)
{
    if (!api.debug) return;
    api.log(prefix);
    api.log(api.animations[look->body]);
    api.log(" umbrella=");
    api.log(umbrella_animations[look->umbrella]);
    api.log("\r\n");
}

static CatLook sample_look(void *cat)
{
    CatLook look = {0, CAT_PHASE_UNKNOWN, 0, CAT_UMBRELLA_CLOSED, CAT_PHASE_UNKNOWN, CAT_BODY_VISIBLE};
    void *visibility = field(cat, CAT_VISIBILITY);
    void *mask = visibility ? api.get_mask(visibility) : NULL;
    if (mask && !api.get_bit(mask, 0)) look.flags = 0;

    if (source_cat == cat) look.body = source_body;
    int64_t duration = 0;
    /* TheCat+0xec is an engine action mode, not a 1:1 index into the clip list. */
    void *actor = field(cat, CAT_ACTOR);
    void *state = visible_body_clip(actor, &look.body, &duration);
    if (!state) state = clip_state(actor, api.animations[look.body], &duration);
    int64_t start = state ? api.get_start(state) : 0;
    _Bool changed = source_cat != cat || source_body != look.body;
    if (changed || (state && (source_state != state || source_start != start))) ++source_epoch;
    source_cat = cat;
    source_body = look.body;
    if (state || changed) {
        source_state = state;
        source_start = start;
    }
    look.body_epoch = source_epoch;
    look.body_phase = sample_phase(state, duration, body_loops(look.body));

    void *umbrella = field(cat, CAT_UMBRELLA_ACTOR);
    if (!umbrella) return look;
    if (look.flags & CAT_BODY_VISIBLE) look.flags |= CAT_UMBRELLA_VISIBLE;
    unsigned int selected = int_field(cat, CAT_UMBRELLA_INDEX);
    if (selected != CAT_UMBRELLA_OPEN) selected = CAT_UMBRELLA_CLOSE;
    void *best = clip_state(umbrella, umbrella_animations[selected], &duration);
    float best_ratio = best ? api.get_blend(best) : 0;
    for (unsigned int index = CAT_UMBRELLA_FALL; index < CAT_UMBRELLA_CLIP_COUNT; ++index) {
        int64_t candidate_duration;
        void *candidate = clip_state(umbrella, umbrella_animations[index], &candidate_duration);
        float ratio = candidate ? api.get_blend(candidate) : 0;
        if (ratio > best_ratio && ratio <= 1.0f) {
            selected = index;
            best_ratio = ratio;
            best = candidate;
            duration = candidate_duration;
        }
    }
    look.umbrella = selected;
    look.umbrella_phase = best ? sample_phase(best, duration, selected == CAT_UMBRELLA_FALL_IDLE) : CAT_PHASE_END;
    return look;
}

static void apply_phase(void *actor, const char *name, uint32_t phase, _Bool loops, _Bool changed)
{
    if (changed && !api.set_animation(actor, name)) return;
    if (phase == CAT_PHASE_UNKNOWN) return;
    int64_t duration;
    void *state = clip_state(actor, name, &duration);
    if (!state) return;
    if (!loops && phase == CAT_PHASE_END) {
        /* igActor's generic playback wraps. Keep the last frame of an accepted one-shot. */
        api.set_time_scale(state, 0.0f);
        api.set_bias(state, duration - 1);
        api.set_clip_time(state, duration - 1);
        return;
    }
    int64_t raw = api.get_clip_time(state);
    if (raw < INT64_MIN + time_bound || raw > INT64_MAX - time_bound) return;
    int64_t current = phase_time(state, duration, loops);
    int64_t wanted = (int64_t)((double)phase / CAT_PHASE_END * (double)duration);
    int64_t delta = wanted - current;
    if (!changed && delta > -INT64_C(60000000) && delta < INT64_C(60000000)) return;
    if (loops && !changed && (delta < -duration + INT64_C(60000000) || delta > duration - INT64_C(60000000))) return;
    int64_t bias = api.get_bias(state);
    if (bias < INT64_MIN + time_bound || bias > INT64_MAX - time_bound) return;
    api.set_bias(state, bias + delta);
    api.set_clip_time(state, raw + delta);
}

static void apply_look(const CatLook *look)
{
    _Bool body_changed = previous_body != look->body || previous_epoch != look->body_epoch;
    _Bool umbrella_changed = previous_umbrella != look->umbrella;
    apply_phase(replica_body, api.animations[look->body], look->body_phase, body_loops(look->body), body_changed);
    if (replica_umbrella)
        apply_phase(replica_umbrella, umbrella_animations[look->umbrella], look->umbrella_phase,
                    look->umbrella == CAT_UMBRELLA_FALL_IDLE, umbrella_changed);
    if (previous_flags != look->flags) {
        (look->flags & CAT_BODY_VISIBLE ? api.show_child : api.hide_child)(body_switch, 0);
        if (umbrella_switch)
            (look->flags & CAT_UMBRELLA_VISIBLE ? api.show_child : api.hide_child)(umbrella_switch, 0);
    }
    if (body_changed || umbrella_changed) log_projection("visual: replica body=", look);
    previous_body = look->body;
    previous_epoch = look->body_epoch;
    previous_umbrella = look->umbrella;
    previous_flags = look->flags;
}

void visual_tick(void *level, void *cat, const char *path, const char *area)
{
    if (!api.enabled || failed) return;
    /* A checkpoint restart can free the animation database even if the scene root is reused. */
    if (cat && int_field(cat, CAT_STATE) == CAT_STATE_RESTART) {
        visual_leave();
        return;
    }
    void *root = cat ? api.get_subgraph(level) : NULL;
    if (parent != root) detach();
    if (!root) {
        source_cat = NULL;
        return;
    }

    /* TheCat::SetupAnimation puts its draw-only transform in this stock slot. */
    void *local_transform = field(cat, CAT_TRANSFORM);
    if (!local_transform) return;
    Matrix *local = api.get_matrix(local_transform);
    if (!local) return;

    Matrix matrix;
    CatLook local_look = sample_look(cat), look;
    static uint32_t logged_epoch, logged_umbrella = UINT32_MAX;
    if (logged_epoch != local_look.body_epoch || logged_umbrella != local_look.umbrella) {
        log_projection("visual: native body=", &local_look);
        logged_epoch = local_look.body_epoch;
        logged_umbrella = local_look.umbrella;
    }
    if (api.peer) {
        if (!pose_exchange(path, area, local, &local_look, &matrix, &look)) {
            detach();
            return;
        }
    } else {
        matrix = *local;
        look = local_look;
        /* Copy the rendered pose, not the physics origin below the model. */
        matrix.values[12] += 1800.0f;
    }

    if (!transform) {
        transform = new_visual(cat);
        if (!transform) {
            api.log("visual: could not build blue Cat\r\n");
            failed = 1;
            return;
        }
        api.ref(root);
        parent = root;
        api.set_matrix(transform, &matrix);
        if (api.append_child(parent, transform) < 0) {
            detach();
            failed = 1;
            api.log("visual: attaching blue Cat failed\r\n");
            return;
        }
        api.log("visual: blue Cat attached to level scene\r\n");
    } else {
        api.set_matrix(transform, &matrix);
    }
    apply_look(&look);
}
