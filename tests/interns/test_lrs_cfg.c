#include <assert.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lrs_cfg.h"
#include "pho_types.h"
#include "pho_common.h"

#include <cmocka.h>

#define ASSERT_VALID_GET_TIME(rc, res, sec, nsec) \
do {                                              \
    assert_int_equal(rc, -rc);                    \
    assert_int_equal(res.tv_sec, sec);            \
    assert_int_equal(res.tv_nsec, nsec);          \
} while (0)

static void gcttv_valid_multiple_tokens(void **state)
{
    struct timespec res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_time_ms", "dir=0,tape=1000003", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_time_ms_value(PHO_RSC_DIR, &res);
    ASSERT_VALID_GET_TIME(rc, res, 0, 0);

    rc = get_cfg_sync_time_ms_value(PHO_RSC_TAPE, &res);
    ASSERT_VALID_GET_TIME(rc, res, 1000, 3000000);
}

static void gcttv_valid_sole_token(void **state)
{
    struct timespec res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_time_ms", "dir=1", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_time_ms_value(PHO_RSC_DIR, &res);
    ASSERT_VALID_GET_TIME(rc, res, 0, 1000000);

    rc = get_cfg_sync_time_ms_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -EINVAL);
}

static void gcttv_valid_no_token(void **state)
{
    struct timespec res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_time_ms", "", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_time_ms_value(PHO_RSC_DIR, &res);
    assert_int_equal(rc, -EINVAL);

    rc = get_cfg_sync_time_ms_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -EINVAL);
}

static void gcttv_invalid_strings(void **state)
{
    struct timespec res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_time_ms", "dir=60p,tape=", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_time_ms_value(PHO_RSC_DIR, &res);
    assert_int_equal(rc, -EINVAL);

    rc = get_cfg_sync_time_ms_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -EINVAL);
}

static void gcttv_invalid_numbers(void **state)
{
    struct timespec res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_time_ms",
                "dir=-1,tape=20000000000000000000", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_time_ms_value(PHO_RSC_DIR, &res);
    assert_int_equal(rc, -ERANGE);

    rc = get_cfg_sync_time_ms_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -ERANGE);
}

static void gcitv_valid_multiple_tokens(void **state)
{
    struct timespec res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_idle_ms", "dir=1001,tape=1000003", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_idle_ms_value(PHO_RSC_DIR, &res);
    ASSERT_VALID_GET_TIME(rc, res, 1, 1000000);

    rc = get_cfg_sync_idle_ms_value(PHO_RSC_TAPE, &res);
    ASSERT_VALID_GET_TIME(rc, res, 1000, 3000000);
}

static void gcitv_valid_sole_token(void **state)
{
    struct timespec res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_idle_ms", "dir=1", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_idle_ms_value(PHO_RSC_DIR, &res);
    ASSERT_VALID_GET_TIME(rc, res, 0, 1000000);

    rc = get_cfg_sync_idle_ms_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -EINVAL);
}

static void gcitv_valid_no_token(void **state)
{
    struct timespec res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_idle_ms", "", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_idle_ms_value(PHO_RSC_DIR, &res);
    assert_int_equal(rc, -EINVAL);

    rc = get_cfg_sync_idle_ms_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -EINVAL);
}

static void gcitv_invalid_strings(void **state)
{
    struct timespec res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_idle_ms", "dir=60p,tape=", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_idle_ms_value(PHO_RSC_DIR, &res);
    assert_int_equal(rc, -EINVAL);

    rc = get_cfg_sync_idle_ms_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -EINVAL);
}

static void gcitv_invalid_numbers(void **state)
{
    struct timespec res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_idle_ms",
                "dir=-1,tape=20000000000000000000", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_idle_ms_value(PHO_RSC_DIR, &res);
    assert_int_equal(rc, -ERANGE);

    rc = get_cfg_sync_idle_ms_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -ERANGE);
}

static void gcitv_default_values(void **state)
{
    struct timespec res;
    int rc;

    (void)state;

    rc = unsetenv("PHOBOS_LRS_sync_idle_ms");
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_idle_ms_value(PHO_RSC_DIR, &res);
    ASSERT_VALID_GET_TIME(rc, res, 0, 0);

    rc = get_cfg_sync_idle_ms_value(PHO_RSC_TAPE, &res);
    ASSERT_VALID_GET_TIME(rc, res, 0, 0);

    rc = get_cfg_sync_idle_ms_value(PHO_RSC_RADOS_POOL, &res);
    ASSERT_VALID_GET_TIME(rc, res, 0, 0);
}

#define ASSERT_VALID_GET_NB_REQ(rc, res, val) \
do {                                          \
    assert_int_equal(rc, -rc);                \
    assert_int_equal(res, val);               \
} while (0)

static void gcntv_valid_multiple_tokens(void **state)
{
    unsigned int res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_nb_req", "dir=1,tape=20", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_nb_req_value(PHO_RSC_DIR, &res);
    ASSERT_VALID_GET_NB_REQ(rc, res, 1);

    rc = get_cfg_sync_nb_req_value(PHO_RSC_TAPE, &res);
    ASSERT_VALID_GET_NB_REQ(rc, res, 20);
}

static void gcntv_valid_sole_token(void **state)
{
    unsigned int res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_nb_req", "dir=10", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_nb_req_value(PHO_RSC_DIR, &res);
    ASSERT_VALID_GET_NB_REQ(rc, res, 10);

    rc = get_cfg_sync_nb_req_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -EINVAL);
}

static void gcntv_valid_no_token(void **state)
{
    unsigned int res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_nb_req", "", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_nb_req_value(PHO_RSC_DIR, &res);
    assert_int_equal(rc, -EINVAL);

    rc = get_cfg_sync_nb_req_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -EINVAL);
}

static void gcntv_invalid_strings(void **state)
{
    unsigned int res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_nb_req", "dir=60p,tape=", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_nb_req_value(PHO_RSC_DIR, &res);
    assert_int_equal(rc, -EINVAL);

    rc = get_cfg_sync_nb_req_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -EINVAL);
}

static void gcntv_invalid_numbers(void **state)
{
    unsigned int res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_nb_req",
                "dir=-1,tape=10000000000", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_nb_req_value(PHO_RSC_DIR, &res);
    assert_int_equal(rc, -ERANGE);

    rc = get_cfg_sync_nb_req_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -ERANGE);
}

#define ASSERT_VALID_GET_WRITTEN_SIZE(rc, res, val) \
do {                                                \
    assert_int_equal(rc, -rc);                      \
    assert_int_equal(res, val);                     \
} while (0)

static void gcwtv_valid_multiple_tokens(void **state)
{
    unsigned long res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_wsize_kb", "dir=1,tape=20", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_wsize_value(PHO_RSC_DIR, &res);
    ASSERT_VALID_GET_NB_REQ(rc, res, 1024);

    rc = get_cfg_sync_wsize_value(PHO_RSC_TAPE, &res);
    ASSERT_VALID_GET_NB_REQ(rc, res, 20 * 1024);
}

static void gcwtv_valid_sole_token(void **state)
{
    unsigned long res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_wsize_kb", "dir=10", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_wsize_value(PHO_RSC_DIR, &res);
    ASSERT_VALID_GET_NB_REQ(rc, res, 10 * 1024);

    rc = get_cfg_sync_wsize_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -EINVAL);
}

static void gcwtv_valid_no_token(void **state)
{
    unsigned long res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_wsize_kb", "", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_wsize_value(PHO_RSC_DIR, &res);
    assert_int_equal(rc, -EINVAL);

    rc = get_cfg_sync_wsize_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -EINVAL);
}

static void gcwtv_invalid_strings(void **state)
{
    unsigned long res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_wsize_kb", "dir=60p,tape=", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_wsize_value(PHO_RSC_DIR, &res);
    assert_int_equal(rc, -EINVAL);

    rc = get_cfg_sync_wsize_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -EINVAL);
}

static void gcwtv_invalid_numbers(void **state)
{
    unsigned long res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_sync_wsize_kb",
                "dir=-1,tape=20000000000000000", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_sync_wsize_value(PHO_RSC_DIR, &res);
    assert_int_equal(rc, -ERANGE);

    rc = get_cfg_sync_wsize_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -ERANGE);
}

static void gcumrv_valid_multiple_tokens(void **state)
{
    bool res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_use_media_ranking", "dir=true,tape=false", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_use_media_ranking_value(PHO_RSC_DIR, &res);
    assert_int_equal(rc, -rc);
    assert_true(res);

    rc = get_cfg_use_media_ranking_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -rc);
    assert_false(res);
}

static void gcumrv_valid_sole_token(void **state)
{
    bool res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_use_media_ranking", "tape=true", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_use_media_ranking_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -rc);
    assert_true(res);

    rc = get_cfg_use_media_ranking_value(PHO_RSC_DIR, &res);
    assert_int_equal(rc, -EINVAL);
}

static void gcumrv_valid_no_token(void **state)
{
    bool res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_use_media_ranking", "", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_use_media_ranking_value(PHO_RSC_DIR, &res);
    assert_int_equal(rc, -EINVAL);

    rc = get_cfg_use_media_ranking_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -EINVAL);
}

static void gcumrv_invalid_strings(void **state)
{
    bool res;
    int rc;

    (void)state;

    rc = setenv("PHOBOS_LRS_use_media_ranking", "dir=yes,tape=", 1);
    assert_int_equal(rc, -rc);

    rc = get_cfg_use_media_ranking_value(PHO_RSC_DIR, &res);
    assert_int_equal(rc, -EINVAL);

    rc = get_cfg_use_media_ranking_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -EINVAL);
}

static void gcumrv_default_values(void **state)
{
    bool res;
    int rc;

    (void)state;

    rc = unsetenv("PHOBOS_LRS_use_media_ranking");
    assert_int_equal(rc, -rc);

    rc = get_cfg_use_media_ranking_value(PHO_RSC_TAPE, &res);
    assert_int_equal(rc, -rc);
    assert_true(res);

    rc = get_cfg_use_media_ranking_value(PHO_RSC_DIR, &res);
    assert_int_equal(rc, -rc);
    assert_false(res);

    rc = get_cfg_use_media_ranking_value(PHO_RSC_RADOS_POOL, &res);
    assert_int_equal(rc, -rc);
    assert_false(res);
}

int main(void)
{
    const struct CMUnitTest get_time_threshold_test_cases[] = {
        cmocka_unit_test(gcttv_valid_multiple_tokens),
        cmocka_unit_test(gcttv_valid_sole_token),
        cmocka_unit_test(gcttv_valid_no_token),
        cmocka_unit_test(gcttv_invalid_strings),
        cmocka_unit_test(gcttv_invalid_numbers),
    };

    const struct CMUnitTest get_idle_threshold_test_cases[] = {
        cmocka_unit_test(gcitv_valid_multiple_tokens),
        cmocka_unit_test(gcitv_valid_sole_token),
        cmocka_unit_test(gcitv_valid_no_token),
        cmocka_unit_test(gcitv_invalid_strings),
        cmocka_unit_test(gcitv_invalid_numbers),
        cmocka_unit_test(gcitv_default_values),
    };

    const struct CMUnitTest get_nb_req_threshold_test_cases[] = {
        cmocka_unit_test(gcntv_valid_multiple_tokens),
        cmocka_unit_test(gcntv_valid_sole_token),
        cmocka_unit_test(gcntv_valid_no_token),
        cmocka_unit_test(gcntv_invalid_strings),
        cmocka_unit_test(gcntv_invalid_numbers),
    };

    const struct CMUnitTest get_wsize_threshold_test_cases[] = {
        cmocka_unit_test(gcwtv_valid_multiple_tokens),
        cmocka_unit_test(gcwtv_valid_sole_token),
        cmocka_unit_test(gcwtv_valid_no_token),
        cmocka_unit_test(gcwtv_invalid_strings),
        cmocka_unit_test(gcwtv_invalid_numbers),
    };

    const struct CMUnitTest get_use_media_ranking_test_cases[] = {
        cmocka_unit_test(gcumrv_valid_multiple_tokens),
        cmocka_unit_test(gcumrv_valid_sole_token),
        cmocka_unit_test(gcumrv_valid_no_token),
        cmocka_unit_test(gcumrv_invalid_strings),
        cmocka_unit_test(gcumrv_default_values),
    };

    pho_context_init();
    atexit(pho_context_fini);

    return cmocka_run_group_tests(get_time_threshold_test_cases, NULL, NULL) +
        cmocka_run_group_tests(get_idle_threshold_test_cases, NULL, NULL) +
        cmocka_run_group_tests(get_nb_req_threshold_test_cases, NULL, NULL) +
        cmocka_run_group_tests(get_wsize_threshold_test_cases, NULL, NULL) +
        cmocka_run_group_tests(get_use_media_ranking_test_cases, NULL, NULL);
}
