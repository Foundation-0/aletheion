# Shared between the app and the test suite so both compile the exact same objects.
COCKPIT_STAGE_SRC = $$PWD/../cockpit-stage/src

INCLUDEPATH += $$PWD/src $$COCKPIT_STAGE_SRC
LIBS += -lvterm -lutil

HEADERS += \
    $$PWD/src/pty_terminal.h \
    $$PWD/src/terminal_item.h \
    $$PWD/src/theme_palette.h \
    $$PWD/src/system_commands.h \
    $$PWD/src/deck_controller.h \
    $$PWD/src/status_probe.h \
    $$PWD/src/app_setup.h \
    $$COCKPIT_STAGE_SRC/shm_arena.h

SOURCES += \
    $$PWD/src/pty_terminal.cpp \
    $$PWD/src/terminal_item.cpp \
    $$PWD/src/theme_palette.cpp \
    $$PWD/src/system_commands.cpp \
    $$PWD/src/deck_controller.cpp \
    $$PWD/src/status_probe.cpp \
    $$PWD/src/app_setup.cpp \
    $$COCKPIT_STAGE_SRC/shm_arena.cpp

RESOURCES += $$PWD/src/resources.qrc
