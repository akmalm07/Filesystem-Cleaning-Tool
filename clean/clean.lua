project "Clean"
    location "."
    kind "ConsoleApp"
    language "C++"
    cppdialect "C++23"
    staticruntime "on"

    targetdir ("bin/" .. outputdir .. "/%{prj.name}")
    objdir ("bin-int/" .. outputdir .. "/%{prj.name}")

    includedirs { "global", "include" }
    files { "src/**.cpp", "include/**.h", "global/**.cpp", "global/**.h" }

    filter "configurations:Debug"
        defines "DEBUG"
        symbols "On"
        optimize "Off"
        runtime "Release"

    filter "configurations:Release"
        defines "NDEBUG"
        symbols "Off"
        optimize "On"
        runtime "Release"

    filter "system:windows"
        systemversion "latest"
        defines "PLATFORM_WINDOWS"
        links { "ole32", "uuid" }

    filter "action:vs*"
        defines "_CRT_SECURE_NO_WARNINGS"

    filter {}
