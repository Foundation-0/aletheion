QT += core gui qml quick quickcontrols2 opengl testlib
CONFIG += c++17 testcase warn_on
TARGET = cockpit-stage_tests
TEMPLATE = app

INCLUDEPATH += ../src

HEADERS += \
    ../src/shm_arena.h \
    ../src/math_engine.h \
    ../src/hypr_ipc.h \
    ../src/stage_gl_item.h \
    ../src/backend.h \
    ../src/theme.h \
    ../src/translator.h

SOURCES += \
    cockpit-stage_tests.cpp \
    ../src/shm_arena.cpp \
    ../src/math_engine.cpp \
    ../src/hypr_ipc.cpp \
    ../src/stage_gl_item.cpp \
    ../src/backend.cpp \
    ../src/theme.cpp \
    ../src/translator.cpp

RESOURCES += ../src/resources.qrc
