
#ifndef FILETX_EXPORT_H
#define FILETX_EXPORT_H

#ifdef FILETX_STATIC_DEFINE
#  define FILETX_EXPORT
#  define FILETX_NO_EXPORT
#else
#  ifndef FILETX_EXPORT
#    ifdef filetx_EXPORTS
        /* We are building this library */
#      define FILETX_EXPORT __declspec(dllexport)
#    else
        /* We are using this library */
#      define FILETX_EXPORT __declspec(dllimport)
#    endif
#  endif

#  ifndef FILETX_NO_EXPORT
#    define FILETX_NO_EXPORT 
#  endif
#endif

#ifndef FILETX_DEPRECATED
#  define FILETX_DEPRECATED __declspec(deprecated)
#endif

#ifndef FILETX_DEPRECATED_EXPORT
#  define FILETX_DEPRECATED_EXPORT FILETX_EXPORT FILETX_DEPRECATED
#endif

#ifndef FILETX_DEPRECATED_NO_EXPORT
#  define FILETX_DEPRECATED_NO_EXPORT FILETX_NO_EXPORT FILETX_DEPRECATED
#endif

#if 0 /* DEFINE_NO_DEPRECATED */
#  ifndef FILETX_NO_DEPRECATED
#    define FILETX_NO_DEPRECATED
#  endif
#endif

#endif /* FILETX_EXPORT_H */
