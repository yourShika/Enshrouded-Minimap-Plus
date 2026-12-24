#pragma once
// The version of both DLLs. The numbers come from assets/mod.json through version.props (the only
// place where the version is written). Also included by the resource script.
#if !defined(MINIMAP_VERSION_MAJOR) || !defined(MINIMAP_VERSION_MINOR) || !defined(MINIMAP_VERSION_PATCH)
#error "MINIMAP_VERSION_MAJOR, _MINOR and _PATCH must be defined (version.props does it)"
#endif

#define MINIMAP_VERSION_TEXT_(x) #x
#define MINIMAP_VERSION_TEXT(x) MINIMAP_VERSION_TEXT_(x)
#define MINIMAP_VERSION_STRING \
    MINIMAP_VERSION_TEXT(MINIMAP_VERSION_MAJOR) "." MINIMAP_VERSION_TEXT(MINIMAP_VERSION_MINOR) "." MINIMAP_VERSION_TEXT(MINIMAP_VERSION_PATCH)
