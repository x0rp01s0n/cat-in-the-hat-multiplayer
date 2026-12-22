#ifndef CITH_LANGUAGE_H
#define CITH_LANGUAGE_H

/* Returns 0 if the player closes the first-launch screen. */
int cith_language_startup(void);
const char *cith_language_active(void);
const char *cith_language_name(const char *code);

#endif
