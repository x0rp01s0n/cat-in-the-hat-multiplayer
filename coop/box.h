#ifndef CITH_BOX_H
#define CITH_BOX_H

bool box_init(HMODULE game, HMODULE engine, HMODULE core, bool (*authorize)(void *),
              void (*finalize)(void *));
bool box_is_object(void *object);
const char *box_name(void *object);
int box_id(void *object);
bool box_was_broken(void *level, int id);
bool box_mark_broken(void *level, int id);
bool box_replay(void *level, void *box, uint32_t child_regions);

#endif
