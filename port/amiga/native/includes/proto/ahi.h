#ifndef _PROTO_AHI_H
#define _PROTO_AHI_H

/* AHI (ADE inline) dla bebbo gcc: bez __CONSTLIBBASEDECL__ z ADE. */
#include <clib/ahi_protos.h>
#include <inline/ahi.h>

#ifndef __NOLIBBASE__
extern struct Library *AHIBase;
#endif

#endif
