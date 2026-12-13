QT += core gui qml quick
CONFIG += c++20 release warn_on
TARGET = aletheion-console
TEMPLATE = app

include(sources.pri)
SOURCES += src/main.cpp
