dnl GNU macchanger (maintenance branch).
dnl
dnl Configure-time diagnostics: the optional dependencies of this build
dnl (interface enumeration and the Info manual) are reported with what they
dnl cost when they are missing, so a build problem says what to install and
dnl what still works instead of failing later inside the C sources.

AC_INIT([macchanger], [1.7.0])
AC_CONFIG_SRCDIR([src/main.c])
AC_CONFIG_AUX_DIR([build-aux])
AC_ARG_VAR([MAKEINFO], [Texinfo converter command, optionally including arguments])
macc_makeinfo_requested=$MAKEINFO
AM_INIT_AUTOMAKE([foreign subdir-objects])
AC_USE_SYSTEM_EXTENSIONS

AC_CANONICAL_HOST

m4_ifdef([AM_SILENT_RULES],[AM_SILENT_RULES([yes])])

AC_CONFIG_HEADERS([config.h])
AC_SUBST(VERSION)

AC_PROG_INSTALL
AC_PROG_CC

dnl ---------------------------------------------------------------------------
dnl Optional interface enumeration (macchanger --all)
dnl
dnl This is not a build requirement: when any piece is missing macchanger
dnl still compiles and explicit interface names such as --show eth0 keep
dnl working (see src/main.c). Report every check result and the consequence so
dnl the reader never has to guess why --all is unusable.
dnl
dnl glibc and musl both ship ifaddrs.h, getifaddrs and freeifaddrs;
dnl netpacket/packet.h comes from the Linux kernel headers.
dnl ---------------------------------------------------------------------------
AC_CHECK_HEADERS([ifaddrs.h netpacket/packet.h])
AC_CHECK_FUNCS([getifaddrs freeifaddrs])

macc_enum_complete=yes
macc_enum_details=
macc_enum_missing=
AS_IF([test "x$ac_cv_header_ifaddrs_h" = xyes],
      [macc_enum_details="$macc_enum_details ifaddrs.h"],
      [macc_enum_complete=no; macc_enum_missing="$macc_enum_missing ifaddrs.h"])
AS_IF([test "x$ac_cv_header_netpacket_packet_h" = xyes],
      [macc_enum_details="$macc_enum_details netpacket/packet.h"],
      [macc_enum_complete=no; macc_enum_missing="$macc_enum_missing netpacket/packet.h"])
AS_IF([test "x$ac_cv_func_getifaddrs" = xyes],
      [macc_enum_details="$macc_enum_details getifaddrs()"],
      [macc_enum_complete=no; macc_enum_missing="$macc_enum_missing getifaddrs()"])
AS_IF([test "x$ac_cv_func_freeifaddrs" = xyes],
      [macc_enum_details="$macc_enum_details freeifaddrs()"],
      [macc_enum_complete=no; macc_enum_missing="$macc_enum_missing freeifaddrs()"])

macc_enum_details=${macc_enum_details# }
macc_enum_missing=${macc_enum_missing# }
AS_IF([test "x$macc_enum_complete" = xyes],
      [AC_MSG_NOTICE([interface enumeration enabled (--all works): $macc_enum_details])],
      [AC_MSG_WARN([
macchanger will be built without interface enumeration: --all is disabled and
only explicit interface names (for example --show eth0) are available. To
enable it, install the C library and Linux kernel development headers.
(Debian/Ubuntu: libc6-dev and linux-libc-dev; musl: musl-dev plus linux-libc-dev.)
Available: ${macc_enum_details:-none of the required pieces}
Missing: $macc_enum_missing])])

dnl Documentation handling: --enable-docs=auto|yes|no with an optional
dnl MAKEINFO override. A missing makeinfo is only fatal when it was required.
AC_ARG_ENABLE([docs],
    [AS_HELP_STRING([--enable-docs@<:@=auto/yes/no@:>@], [build Info documentation when makeinfo is available])],
    [], [enable_docs=auto])
AS_CASE([$enable_docs], [auto|yes|no], [], [AC_MSG_ERROR([--enable-docs must be auto, yes, or no])])
AS_IF([test -n "$macc_makeinfo_requested"],
    [MAKEINFO=$macc_makeinfo_requested],
    [AC_PATH_PROG([MAKEINFO_TOOL], [makeinfo])
     AS_IF([test -n "$MAKEINFO_TOOL"], [MAKEINFO=$MAKEINFO_TOOL])])
macc_have_makeinfo=no
AS_IF([$MAKEINFO --version >/dev/null 2>&1], [macc_have_makeinfo=yes])
AS_IF([test "x$enable_docs" = xyes && test "x$macc_have_makeinfo" != xyes],
    [AC_MSG_ERROR([makeinfo is required for --enable-docs=yes; install texinfo (Debian/Ubuntu: texinfo) or set MAKEINFO=/path/to/makeinfo])])
AM_CONDITIONAL([BUILD_DOCS], [test "x$enable_docs" != xno && test "x$macc_have_makeinfo" = xyes])
AS_IF([test "x$enable_docs" = xauto && test "x$macc_have_makeinfo" != xyes],
    [AC_MSG_NOTICE([makeinfo not found; building binary and man page without Info output])])
AS_IF([test "x$enable_docs" = xno],
    [AC_MSG_NOTICE([--enable-docs=no: building binary and man page without Info output])])

dnl Optional tools that are only needed by the test suite and the OUI list
dnl updater. They are never required to build or install macchanger.
AC_PATH_PROG([MACC_PYTHON], [python3 python])
AS_IF([test -n "$MACC_PYTHON"],
      [AC_MSG_NOTICE([optional Python interpreter for make check and tools/IEEE_OUI.py: $MACC_PYTHON])],
      [AC_MSG_NOTICE([no Python interpreter found; the CLI and OUI tests run in the skipped mode of the suite])])

dnl ---------------------------------------------------------------------------
dnl End-of-configure report: toolchain, enabled features and flags in use.
dnl
dnl Reported here so a build or install problem can be described in a report
dnl without re-reading config.log.
dnl ---------------------------------------------------------------------------
macc_cc_report="unknown compiler"
AS_IF([test -n "$CC"],
      [macc_cc_report=$CC
       macc_cc_version=`$macc_cc_report --version 2>/dev/null | head -n 1`
       AS_IF([test -n "$macc_cc_version"], [macc_cc_report=$macc_cc_version])])

AS_CASE([$enable_docs],
    [no], [macc_docs_report="no (--disable-docs)"],
    [yes], [macc_docs_report="yes ($MAKEINFO)"],
    [auto], [AS_IF([test "x$macc_have_makeinfo" = xyes],
                   [macc_docs_report="yes ($MAKEINFO, auto-detected)"],
                   [macc_docs_report="no (makeinfo not found; binary and man page only)"])])

macc_warning_flags=
for macc_flag in -Wall -Wextra -Wpedantic -Wconversion -Werror -Wshadow -Wcast-qual
do
    case " $CFLAGS " in
        *" $macc_flag "*)
            macc_warning_flags="$macc_warning_flags $macc_flag" ;;
    esac
done
macc_warning_report="none"
AS_IF([test -n "$macc_warning_flags"], [macc_warning_report=$macc_warning_flags])

macc_host_report=$host
AS_IF([test -n "$host_alias"], [macc_host_report="$host ($host_alias)"])

macc_prefix_report=$prefix
AS_IF([test "x$macc_prefix_report" = xNONE], [macc_prefix_report=$ac_default_prefix])

AC_MSG_NOTICE([macchanger $VERSION configuration summary:])
AC_MSG_NOTICE([  toolchain:   $macc_cc_report])
AC_MSG_NOTICE([  host:        $macc_host_report])
AC_MSG_NOTICE([  prefix:      $macc_prefix_report])
AC_MSG_NOTICE([  program:     src/macchanger])
AC_MSG_NOTICE([  man page:    macchanger.1])
AC_MSG_NOTICE([  info docs:   $macc_docs_report])
AS_IF([test "x$macc_enum_complete" = xyes],
      [AC_MSG_NOTICE([  enumeration: enabled (--all works)])],
      [AC_MSG_NOTICE([  enumeration: disabled (explicit interface names only)])])
AC_MSG_NOTICE([  warnings:    $macc_warning_report])
AS_IF([test -n "$CFLAGS"], [AC_MSG_NOTICE([  CFLAGS:      $CFLAGS])])

AC_CONFIG_FILES([
Makefile
src/Makefile
data/Makefile
doc/Makefile])
AC_OUTPUT
