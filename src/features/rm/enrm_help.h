#ifndef SHELL_ENHANCE_ENRM_HELP_H
#define SHELL_ENHANCE_ENRM_HELP_H

#define SE_ENRM_ALLOW_TOP_HELP \
    "  --allow-top\n" \
    "      Allow removal of an entry directly under /, such as /testdir.\n" \
    "      By default, enrm refuses to remove these entries.\n" \
    "      The root directory / remains protected.\n" \
    "\n" \
    "Example: enrm -r --allow-top /testdir\n"

#endif
