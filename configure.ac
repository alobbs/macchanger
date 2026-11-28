AC_INIT([macchanger], [1.7.0])
AC_CONFIG_SRCDIR([src/main.c])
AC_CONFIG_AUX_DIR([build-aux])
AM_INIT_AUTOMAKE([foreign subdir-objects])
AC_USE_SYSTEM_EXTENSIONS

m4_ifdef([AM_SILENT_RULES],[AM_SILENT_RULES([yes])])

AC_CONFIG_HEADERS([config.h])
AC_SUBST(VERSION)

AC_PROG_INSTALL
AC_PROG_CC
AC_CHECK_FUNCS([getifaddrs])
AC_ARG_ENABLE([docs],
    [AS_HELP_STRING([--enable-docs@<:@=auto/yes/no@:>@], [build Info documentation when makeinfo is available])],
    [], [enable_docs=auto])
AS_CASE([$enable_docs], [auto|yes|no], [], [AC_MSG_ERROR([--enable-docs must be auto, yes, or no])])
AC_PATH_PROG([MAKEINFO_TOOL], [makeinfo])
AS_IF([test "x$enable_docs" = xyes && test -z "$MAKEINFO_TOOL"],
    [AC_MSG_ERROR([makeinfo is required for --enable-docs=yes])])
AM_CONDITIONAL([BUILD_DOCS], [test "x$enable_docs" != xno && test -n "$MAKEINFO_TOOL"])
AS_IF([test -n "$MAKEINFO_TOOL"], [MAKEINFO="$MAKEINFO_TOOL"])
AS_IF([test "x$enable_docs" = xauto && test -z "$MAKEINFO_TOOL"],
    [AC_MSG_NOTICE([makeinfo not found; building binary and man page without Info output])])

AC_CONFIG_FILES([
Makefile
src/Makefile
data/Makefile
doc/Makefile])
AC_OUTPUT
