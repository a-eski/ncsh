/* Copyright ncsh (C) by Alex Eski 2027 */
/* shopts.h: the options of shopt, in the order it lists them */

#pragma once

/* SHOPTS
 * X(id, name, whether it's on by default, what setting it does): see Shopt_Kind in shopt.c.
 */
#define SHOPTS(X)                                                                                                      \
    X(AUTOCD, "autocd", false, SK_WORKS)                                                                               \
    X(ASSOC_EXPAND_ONCE, "assoc_expand_once", false, SK_IGNORED)                                                       \
    X(CDABLE_VARS, "cdable_vars", false, SK_UNSUPPORTED)                                                               \
    X(CDSPELL, "cdspell", false, SK_IGNORED)                                                                           \
    X(CHECKHASH, "checkhash", false, SK_IGNORED)                                                                       \
    X(CHECKJOBS, "checkjobs", false, SK_UNSUPPORTED)                                                                   \
    X(CHECKWINSIZE, "checkwinsize", true, SK_IGNORED)                                                                  \
    X(CMDHIST, "cmdhist", true, SK_IGNORED)                                                                            \
    X(COMPAT31, "compat31", false, SK_UNSUPPORTED)                                                                     \
    X(COMPAT32, "compat32", false, SK_UNSUPPORTED)                                                                     \
    X(COMPAT40, "compat40", false, SK_UNSUPPORTED)                                                                     \
    X(COMPAT41, "compat41", false, SK_UNSUPPORTED)                                                                     \
    X(COMPAT42, "compat42", false, SK_UNSUPPORTED)                                                                     \
    X(COMPAT43, "compat43", false, SK_UNSUPPORTED)                                                                     \
    X(COMPAT44, "compat44", false, SK_UNSUPPORTED)                                                                     \
    X(COMPLETE_FULLQUOTE, "complete_fullquote", true, SK_IGNORED)                                                      \
    X(DIREXPAND, "direxpand", false, SK_IGNORED)                                                                       \
    X(DIRSPELL, "dirspell", false, SK_IGNORED)                                                                         \
    X(DOTGLOB, "dotglob", false, SK_WORKS)                                                                             \
    X(EXECFAIL, "execfail", false, SK_WORKS)                                                                           \
    X(EXPAND_ALIASES, "expand_aliases", false, SK_WORKS)                                                               \
    X(EXTDEBUG, "extdebug", false, SK_UNSUPPORTED)                                                                     \
    X(EXTGLOB, "extglob", false, SK_WORKS)                                                                             \
    X(EXTQUOTE, "extquote", true, SK_UNSUPPORTED)                                                                      \
    X(FAILGLOB, "failglob", false, SK_WORKS)                                                                           \
    X(FORCE_FIGNORE, "force_fignore", true, SK_IGNORED)                                                                \
    X(GLOBASCIIRANGES, "globasciiranges", true, SK_IGNORED)                                                            \
    X(GLOBSKIPDOTS, "globskipdots", true, SK_UNSUPPORTED)                                                              \
    X(GLOBSTAR, "globstar", false, SK_WORKS)                                                                           \
    X(GNU_ERRFMT, "gnu_errfmt", false, SK_IGNORED)                                                                     \
    X(HISTAPPEND, "histappend", false, SK_IGNORED)                                                                     \
    X(HISTREEDIT, "histreedit", false, SK_IGNORED)                                                                     \
    X(HISTVERIFY, "histverify", false, SK_IGNORED)                                                                     \
    X(HOSTCOMPLETE, "hostcomplete", true, SK_IGNORED)                                                                  \
    X(HUPONEXIT, "huponexit", false, SK_UNSUPPORTED)                                                                   \
    X(INHERIT_ERREXIT, "inherit_errexit", false, SK_WORKS)                                                             \
    X(INTERACTIVE_COMMENTS, "interactive_comments", true, SK_UNSUPPORTED)                                              \
    X(LASTPIPE, "lastpipe", false, SK_WORKS)                                                                           \
    X(LITHIST, "lithist", false, SK_IGNORED)                                                                           \
    X(LOCALVAR_INHERIT, "localvar_inherit", false, SK_UNSUPPORTED)                                                     \
    X(LOCALVAR_UNSET, "localvar_unset", false, SK_UNSUPPORTED)                                                         \
    X(LOGIN_SHELL, "login_shell", false, SK_READONLY)                                                                  \
    X(MAILWARN, "mailwarn", false, SK_IGNORED)                                                                         \
    X(NO_EMPTY_CMD_COMPLETION, "no_empty_cmd_completion", false, SK_IGNORED)                                           \
    X(NOCASEGLOB, "nocaseglob", false, SK_WORKS)                                                                       \
    X(NOCASEMATCH, "nocasematch", false, SK_WORKS)                                                                     \
    X(NOEXPAND_TRANSLATION, "noexpand_translation", false, SK_IGNORED)                                                 \
    X(NULLGLOB, "nullglob", false, SK_WORKS)                                                                           \
    X(PATSUB_REPLACEMENT, "patsub_replacement", true, SK_WORKS)                                                        \
    X(PROGCOMP, "progcomp", true, SK_IGNORED)                                                                          \
    X(PROGCOMP_ALIAS, "progcomp_alias", false, SK_IGNORED)                                                             \
    X(PROMPTVARS, "promptvars", true, SK_WORKS)                                                                        \
    X(RESTRICTED_SHELL, "restricted_shell", false, SK_READONLY)                                                        \
    X(SHIFT_VERBOSE, "shift_verbose", false, SK_WORKS)                                                                 \
    X(SOURCEPATH, "sourcepath", true, SK_WORKS)                                                                        \
    X(VARREDIR_CLOSE, "varredir_close", false, SK_WORKS)                                                               \
    X(XPG_ECHO, "xpg_echo", false, SK_WORKS)

enum Shopt {
#define X(id, name, on, kind) SHOPT_##id,
    SHOPTS(X)
#undef X
    SHOPT_COUNT,
};
