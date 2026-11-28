workspace "cleanCLI"
    architecture "x64"
    startproject "Clean"
    configurations { "Debug", "Release" }

outputdir = "%{cfg.buildcfg}-%{cfg.system}-%{cfg.architecture}"

group "cleanCLI"
    include "clean/clean.lua"
