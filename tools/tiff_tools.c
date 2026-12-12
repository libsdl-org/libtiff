/*
 * Shared helpers for libtiff command line tools.
 */

#include "tiff_tools.h"
#include "tif_config.h"
#include "tiffiop.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>

int TIFFToolsParseMemoryLimitMiB(const char *arg, tmsize_t *limit)
{
    char *end = NULL;
    const char *p;
    unsigned long long value;
    uint64_t bytes;
    tmsize_t limit_value;

    if (arg == NULL || limit == NULL)
    {
        return 0;
    }

    p = arg;
    while (*p != '\0' && isspace((unsigned char)*p))
    {
        ++p;
    }
    if (*p == '-')
    {
        return 0;
    }

    errno = 0;
    value = strtoull(p, &end, 0);

    while (*end != '\0' && isspace((unsigned char)*end))
    {
        ++end;
    }

    if (errno != 0 || end == p || *end != '\0')
    {
        return 0;
    }

    bytes = _TIFFMultiply64(NULL, (uint64_t)value, (uint64_t)1024U * 1024U,
                            "memory limit");
    if (bytes == 0 && value != 0)
    {
        return 0;
    }

    limit_value = _TIFFCastUInt64ToSSize(NULL, bytes, "memory limit");
    if (limit_value == 0 && bytes != 0)
    {
        return 0;
    }

    *limit = limit_value;
    return 1;
}

/* Whether only white space follows *p; the end of a whole-string number. */
static int OnlySpaceFollows(const char *p)
{
    while (*p != '\0' && isspace((unsigned char)*p))
    {
        ++p;
    }
    return *p == '\0';
}

/* Whether @p str is white space, then (if @p sign_ok, or for '+') a sign,
 * then a digit or a decimal point. This lets strtol() and strtod() be given
 * only numbers: they would also accept "inf", "nan" and, for strtoull(), a
 * minus sign, which it negates. */
static int StartsWithNumber(const char *str, int sign_ok)
{
    const char *p = str;
    while (*p != '\0' && isspace((unsigned char)*p))
    {
        ++p;
    }
    if (*p == '+' || (sign_ok && *p == '-'))
    {
        ++p;
    }
    return *p == '.' || isdigit((unsigned char)*p);
}

int TIFFToolsParseInt64(const char *str, const char **end, int64_t min,
                        int64_t max, int64_t *value)
{
    char *stop = NULL;
    long long v;

    if (str == NULL || value == NULL || !StartsWithNumber(str, 1))
    {
        return 0;
    }
    errno = 0;
    v = strtoll(str, &stop, 10);
    if (errno != 0 || stop == str || (end == NULL && !OnlySpaceFollows(stop)))
    {
        return 0;
    }
    if (v < min || v > max)
    {
        return 0;
    }
    *value = (int64_t)v;
    if (end != NULL)
    {
        *end = stop;
    }
    return 1;
}

int TIFFToolsParseUInt64(const char *str, const char **end, uint64_t min,
                         uint64_t max, uint64_t *value)
{
    char *stop = NULL;
    unsigned long long v;

    if (str == NULL || value == NULL || !StartsWithNumber(str, 0))
    {
        return 0;
    }
    errno = 0;
    v = strtoull(str, &stop, 10);
    if (errno != 0 || stop == str || (end == NULL && !OnlySpaceFollows(stop)))
    {
        return 0;
    }
    if (v < min || v > max)
    {
        return 0;
    }
    *value = (uint64_t)v;
    if (end != NULL)
    {
        *end = stop;
    }
    return 1;
}

int TIFFToolsParseInt(const char *str, const char **end, int min, int max,
                      int *value)
{
    int64_t v;

    if (value == NULL || !TIFFToolsParseInt64(str, end, min, max, &v))
    {
        return 0;
    }
    *value = (int)v;
    return 1;
}

int TIFFToolsParseUInt16(const char *str, const char **end, uint16_t min,
                         uint16_t max, uint16_t *value)
{
    int64_t v;

    if (value == NULL || !TIFFToolsParseInt64(str, end, min, max, &v))
    {
        return 0;
    }
    *value = (uint16_t)v;
    return 1;
}

int TIFFToolsParseUInt32(const char *str, const char **end, uint32_t min,
                         uint32_t max, uint32_t *value)
{
    int64_t v;

    if (value == NULL || !TIFFToolsParseInt64(str, end, min, max, &v))
    {
        return 0;
    }
    *value = (uint32_t)v;
    return 1;
}

int TIFFToolsParseDouble(const char *str, const char **end, double min,
                         double max, double *value)
{
    char *stop = NULL;
    double v;

    if (str == NULL || value == NULL || !StartsWithNumber(str, 1))
    {
        return 0;
    }
    errno = 0;
    v = strtod(str, &stop);
    if (stop == str || (end == NULL && !OnlySpaceFollows(stop)))
    {
        return 0;
    }
    /* Overflow gives an infinity; underflow gives a value near zero, which
     * the range check handles as any other. */
    if ((errno == ERANGE && isinf(v)) || !(v >= min && v <= max))
    {
        return 0;
    }
    *value = v;
    if (end != NULL)
    {
        *end = stop;
    }
    return 1;
}

int TIFFToolsParseFloat(const char *str, const char **end, float min, float max,
                        float *value)
{
    double v;

    if (value == NULL ||
        !TIFFToolsParseDouble(str, end, (double)min, (double)max, &v))
    {
        return 0;
    }
    *value = (float)v;
    return 1;
}

/* Whether a suboption number ended where the next suboption starts. */
static int AtSuboptEnd(const char *end) { return *end == ':' || *end == '\0'; }

int TIFFToolsParseSuboptInt(const char *str, int min, int max, int *value)
{
    const char *end = NULL;
    int v;

    if (value == NULL || !TIFFToolsParseInt(str, &end, min, max, &v) ||
        !AtSuboptEnd(end))
    {
        return 0;
    }
    *value = v;
    return 1;
}

int TIFFToolsParseSuboptUInt16(const char *str, uint16_t min, uint16_t max,
                               uint16_t *value)
{
    const char *end = NULL;
    uint16_t v;

    if (value == NULL || !TIFFToolsParseUInt16(str, &end, min, max, &v) ||
        !AtSuboptEnd(end))
    {
        return 0;
    }
    *value = v;
    return 1;
}

int TIFFToolsParseSuboptDouble(const char *str, double min, double max,
                               double *value)
{
    const char *end = NULL;
    double v;

    if (value == NULL || !TIFFToolsParseDouble(str, &end, min, max, &v) ||
        !AtSuboptEnd(end))
    {
        return 0;
    }
    *value = v;
    return 1;
}

int TIFFToolsParseRowsPerStrip(const char *str, uint32_t *value)
{
    int64_t v;

    if (value == NULL || !TIFFToolsParseInt64(str, NULL, -1, UINT32_MAX, &v))
    {
        return 0;
    }
    *value = (uint32_t)v;
    return 1;
}

int TIFFToolsOutputRemovable(const char *path, int appending)
{
    struct stat st;

    if (stat(path, &st) != 0)
    {
        return errno == ENOENT;
    }
    if (appending)
    {
        return 0;
    }
    return (st.st_mode & S_IFMT) == S_IFREG;
}
