#pragma once
#include <signal.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct bestlineCompletions {
    unsigned long len;
    char **cvec;   /* the whole line with each completion */
    char **labels; /* what the list shows for each, 0 for the line */
    char *common;  /* the line with what several completions start with, 0 when that's no more than what was typed */
} bestlineCompletions;

typedef void(bestlineCompletionCallback)(const char *, int,
                                         bestlineCompletions *);
typedef char *(bestlineHintsCallback)(const char *, const char **, const char **);
typedef void(bestlineFreeHintsCallback)(void *);
typedef unsigned(bestlineXlatCallback)(unsigned);
typedef void(bestlineOnHistoryLoadedCallback(const char *, int));
typedef void(bestlineHistoryCleanCallback(void));
typedef void(bestlineHistoryRemoveCallback(const char *));
typedef void(bestlineHistoryAddCallback(const char *));

void bestlineSetCompletionCallback(bestlineCompletionCallback *);
void bestlineSetHintsCallback(bestlineHintsCallback *);
void bestlineSetFreeHintsCallback(bestlineFreeHintsCallback *);
void bestlineAddCompletion(bestlineCompletions *, const char *);
void bestlineAddCompletionLabel(bestlineCompletions *, const char *, const char *);
void bestlineSetCompletionCommon(bestlineCompletions *, const char *);
void bestlineSetXlatCallback(bestlineXlatCallback *);
void bestlineSetOnHistoryLoadedCallback(bestlineOnHistoryLoadedCallback *);
void bestlineSetOnHistoryCleanCallback(bestlineHistoryCleanCallback *);
void bestlineSetOnHistoryRemoveCallback(bestlineHistoryRemoveCallback *);
void bestlineSetOnHistoryAddCallback(bestlineHistoryAddCallback *);

char *bestline(const char *);
char *bestlineInit(const char *, const char *);
char *bestlineRaw(const char *, int, int);
char *bestlineRawInit(const char *, const char *, int, int);
char *bestlineWithHistory(const char *, const char *);
int bestlineHistoryAdd(const char *);
int bestlineHistoryLoad(const char *);
int bestlineHistorySave(const char *);
int bestlineHistoryPrint(int fd);
unsigned bestlineHistoryCount();
void bestlinePromptSplit(char *, char *);
char **bestlineHistory();
int bestlineHistoryClean();
int bestlineHistoryRemove(const char *);
int bestlineHistoryAddSave(const char *);
void bestlineBalanceMode(char);
void bestlineEmacsMode(char);
void bestlineClearScreen(int);
void bestlineDisableRawMode(void);
void bestlineFree(void *);
void bestlineFreeCompletions(bestlineCompletions *);
void bestlineHistoryFree(void);
void bestlineLlamaMode(char);
void bestlineMaskModeDisable(void);
void bestlineMaskModeEnable(void);
void bestlineNoSuspendMode(char);
void bestlineTabAcceptsMode(char);
void bestlineSetStopFlag(const volatile sig_atomic_t *);

void bestlineUserIO(int (*)(int, void *, int), int (*)(int, const void *, int),
                    int (*)(int, int, int));

int bestlineCharacterWidth(int);
char bestlineIsSeparator(unsigned);
char bestlineNotSeparator(unsigned);
char bestlineIsXeparator(unsigned);
unsigned bestlineUppercase(unsigned);
unsigned bestlineLowercase(unsigned);
long bestlineReadCharacter(int, char *, unsigned long);

#ifdef __cplusplus
}
#endif
