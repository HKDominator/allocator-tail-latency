#include "atl/sizedist.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define ATL_MAX_COMPONENTS 16

static void set_err(char *errbuf, size_t errlen, const char *fmt, ...)
{
    if (!errbuf || errlen == 0)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(errbuf, errlen, fmt, ap);
    va_end(ap);
}

static const char *skip_space(const char *p)
{
    while (*p && isspace((unsigned char)*p))
        p++;
    return p;
}

/* Parse a floating point number, advancing *pp. Returns 0 on success. */
static int parse_number(const char **pp, double *out)
{
    const char *p = skip_space(*pp);
    char *end = NULL;
    double v = strtod(p, &end);
    if (end == p)
        return -1;
    *out = v;
    *pp = end;
    return 0;
}

static int expect_char(const char **pp, char c)
{
    const char *p = skip_space(*pp);
    if (*p != c)
        return -1;
    *pp = p + 1;
    return 0;
}

atl_sizedist *atl_sizedist_parse(const char *spec,
                                 size_t min_size,
                                 size_t max_size,
                                 char *errbuf,
                                 size_t errlen)
{
    if (!spec || !*spec) {
        set_err(errbuf, errlen, "empty size distribution specification");
        return NULL;
    }
    if (min_size < 1 || max_size < min_size) {
        set_err(errbuf, errlen,
                "invalid size bounds [%zu, %zu]", min_size, max_size);
        return NULL;
    }

    atl_sizedist *d = calloc(1, sizeof(*d));
    if (!d) {
        set_err(errbuf, errlen, "out of memory");
        return NULL;
    }
    d->components = calloc(ATL_MAX_COMPONENTS, sizeof(atl_size_component));
    d->spec = strdup(spec);
    if (!d->components || !d->spec) {
        set_err(errbuf, errlen, "out of memory");
        atl_sizedist_destroy(d);
        return NULL;
    }
    d->min_size = min_size;
    d->max_size = max_size;

    const char *p = spec;
    double weight_sum = 0.0;

    for (;;) {
        if (d->count >= ATL_MAX_COMPONENTS) {
            set_err(errbuf, errlen, "more than %d mixture components",
                    ATL_MAX_COMPONENTS);
            atl_sizedist_destroy(d);
            return NULL;
        }

        atl_size_component *c = &d->components[d->count];

        double w;
        if (parse_number(&p, &w) != 0) {
            set_err(errbuf, errlen,
                    "expected a weight at \"%.20s\"", skip_space(p));
            atl_sizedist_destroy(d);
            return NULL;
        }
        if (!(w > 0.0)) {
            set_err(errbuf, errlen, "component weight must be positive, got %g", w);
            atl_sizedist_destroy(d);
            return NULL;
        }
        if (expect_char(&p, ':') != 0) {
            set_err(errbuf, errlen, "expected ':' after weight at \"%.20s\"",
                    skip_space(p));
            atl_sizedist_destroy(d);
            return NULL;
        }

        p = skip_space(p);
        if (strncmp(p, "fixed", 5) == 0) {
            p += 5;
            c->kind = ATL_SIZE_FIXED;
            if (expect_char(&p, '(') != 0 || parse_number(&p, &c->a) != 0 ||
                expect_char(&p, ')') != 0) {
                set_err(errbuf, errlen, "malformed fixed(size) at \"%.20s\"", p);
                atl_sizedist_destroy(d);
                return NULL;
            }
            if (c->a < 1.0) {
                set_err(errbuf, errlen, "fixed size must be at least 1, got %g", c->a);
                atl_sizedist_destroy(d);
                return NULL;
            }
        } else if (strncmp(p, "uniform", 7) == 0) {
            p += 7;
            c->kind = ATL_SIZE_UNIFORM;
            if (expect_char(&p, '(') != 0 || parse_number(&p, &c->a) != 0 ||
                expect_char(&p, ',') != 0 || parse_number(&p, &c->b) != 0 ||
                expect_char(&p, ')') != 0) {
                set_err(errbuf, errlen, "malformed uniform(lo,hi) at \"%.20s\"", p);
                atl_sizedist_destroy(d);
                return NULL;
            }
            if (c->a < 1.0 || c->b < c->a) {
                set_err(errbuf, errlen,
                        "uniform bounds must satisfy 1 <= lo <= hi, got (%g,%g)",
                        c->a, c->b);
                atl_sizedist_destroy(d);
                return NULL;
            }
        } else if (strncmp(p, "lognormal", 9) == 0) {
            p += 9;
            c->kind = ATL_SIZE_LOGNORMAL;
            if (expect_char(&p, '(') != 0 || parse_number(&p, &c->a) != 0 ||
                expect_char(&p, ',') != 0 || parse_number(&p, &c->b) != 0 ||
                expect_char(&p, ')') != 0) {
                set_err(errbuf, errlen,
                        "malformed lognormal(median,sigma) at \"%.20s\"", p);
                atl_sizedist_destroy(d);
                return NULL;
            }
            if (c->a < 1.0 || c->b <= 0.0) {
                set_err(errbuf, errlen,
                        "lognormal needs median >= 1 and sigma > 0, got (%g,%g)",
                        c->a, c->b);
                atl_sizedist_destroy(d);
                return NULL;
            }
        } else {
            set_err(errbuf, errlen,
                    "unknown component kind at \"%.20s\" "
                    "(expected fixed, uniform or lognormal)", p);
            atl_sizedist_destroy(d);
            return NULL;
        }

        c->weight = w;
        weight_sum += w;
        d->count++;

        p = skip_space(p);
        if (*p == ';') {
            p++;
            continue;
        }
        if (*p == '\0')
            break;
        set_err(errbuf, errlen, "trailing text after component: \"%.20s\"", p);
        atl_sizedist_destroy(d);
        return NULL;
    }

    /* Normalise and build the cumulative weights once, so selecting a
     * component at draw time is a single uniform and a short scan. */
    double running = 0.0;
    for (int i = 0; i < d->count; i++) {
        d->components[i].weight /= weight_sum;
        running += d->components[i].weight;
        d->components[i].cumulative = running;
    }
    /* Guard the last cumulative against floating point falling just short of
     * 1.0, which would otherwise leave a draw with no component selected. */
    d->components[d->count - 1].cumulative = 1.0;

    return d;
}

void atl_sizedist_destroy(atl_sizedist *d)
{
    if (!d)
        return;
    free(d->components);
    free(d->spec);
    free(d);
}

size_t atl_sizedist_sample(atl_sizedist *d, atl_rng *r)
{
    double u = atl_rng_double(r);

    const atl_size_component *c = &d->components[d->count - 1];
    for (int i = 0; i < d->count; i++) {
        if (u <= d->components[i].cumulative) {
            c = &d->components[i];
            break;
        }
    }

    double raw;
    switch (c->kind) {
    case ATL_SIZE_FIXED:
        raw = c->a;
        break;
    case ATL_SIZE_UNIFORM:
        raw = c->a + atl_rng_double(r) * (c->b - c->a);
        break;
    case ATL_SIZE_LOGNORMAL:
    default:
        /* median * exp(sigma * Z): the median is the scale parameter, which is
         * what makes the specification readable. */
        raw = c->a * exp(c->b * atl_rng_normal(r));
        break;
    }

    d->drawn++;

    if (!(raw >= 1.0)) {          /* also catches NaN */
        d->clamped_low++;
        return d->min_size;
    }

    size_t size = (size_t)(raw + 0.5);
    if (size < d->min_size) {
        d->clamped_low++;
        return d->min_size;
    }
    if (size > d->max_size) {
        d->clamped_high++;
        return d->max_size;
    }
    return size;
}

double atl_sizedist_expected_size(const atl_sizedist *d)
{
    /* Analytic expectation of the mixture before clamping. Used only to turn a
     * live-set byte target into an object count; the preconditioner measures
     * the real figure afterwards rather than trusting this one. */
    double mean = 0.0;
    for (int i = 0; i < d->count; i++) {
        const atl_size_component *c = &d->components[i];
        double m;
        switch (c->kind) {
        case ATL_SIZE_FIXED:
            m = c->a;
            break;
        case ATL_SIZE_UNIFORM:
            m = 0.5 * (c->a + c->b);
            break;
        case ATL_SIZE_LOGNORMAL:
        default:
            /* E[median * e^(sigma Z)] = median * e^(sigma^2 / 2) */
            m = c->a * exp(0.5 * c->b * c->b);
            break;
        }
        mean += c->weight * m;
    }
    return mean;
}

const char *atl_sizedist_spec(const atl_sizedist *d)
{
    return d->spec;
}

void atl_sizedist_write_json(const atl_sizedist *d, FILE *out)
{
    fprintf(out, "{\"spec\":\"");
    for (const char *p = d->spec; *p; p++) {
        if (*p == '"' || *p == '\\')
            fputc('\\', out);
        fputc(*p, out);
    }
    fprintf(out,
            "\",\"min_size\":%zu,\"max_size\":%zu,\"expected_size\":%.6f,"
            "\"drawn\":%llu,\"clamped_low\":%llu,\"clamped_high\":%llu,"
            "\"components\":[",
            d->min_size, d->max_size, atl_sizedist_expected_size(d),
            (unsigned long long)d->drawn,
            (unsigned long long)d->clamped_low,
            (unsigned long long)d->clamped_high);

    static const char *kind_names[] = {"fixed", "uniform", "lognormal"};
    for (int i = 0; i < d->count; i++) {
        const atl_size_component *c = &d->components[i];
        fprintf(out, "%s{\"kind\":\"%s\",\"weight\":%.6f,\"a\":%.6f,\"b\":%.6f}",
                i ? "," : "", kind_names[c->kind], c->weight, c->a, c->b);
    }
    fprintf(out, "]}");
}
