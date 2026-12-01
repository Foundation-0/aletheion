QT += core gui qml quick testlib
CONFIG += c++20 testcase warn_on
TARGET = aletheion-console_tests
TEMPLATE = app

include(../sources.pri)
SOURCES += tst_console.cpp
