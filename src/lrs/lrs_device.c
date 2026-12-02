/* -*- mode: c; c-basic-offset: 4; indent-tabs-mode: nil; -*-
 * vim:expandtab:shiftwidth=4:tabstop=4:
 */
/*
 *  All rights reserved (c) 2014-2024 CEA/DAM.
 *
 *  This file is part of Phobos.
 *
 *  Phobos is free software: you can redistribute it and/or modify it under
 *  the terms of the GNU Lesser General Public License as published by
 *  the Free Software Foundation, either version 2.1 of the License, or
 *  (at your option) any later version.
 *
 *  Phobos is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU Lesser General Public License for more details.
 *
 *  You should have received a copy of the GNU Lesser General Public License
 *  along with Phobos. If not, see <http://www.gnu.org/licenses/>.
 */
/**
 * \brief  Phobos Local Resource Scheduler (LRS)
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <assert.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <unistd.h>

#include "health.h"
#include "lrs_cache.h"
#include "lrs_cfg.h"
#include "lrs_device.h"
#include "lrs_sched.h"
#include "lrs_utils.h"

#include "pho_common.h"
#include "pho_daemon.h"
#include "pho_dss.h"
#include "pho_dss_wrapper.h"
#include "pho_io.h"
#include "pho_ldm.h"
#include "pho_srl_common.h"
#include "pho_type_utils.h"

struct medium_switch_context {
    /** Whether the device is responsible for the error or not.  */
    bool failure_on_device;
};

static int dev_medium_switch(struct lrs_dev *dev,
                             struct media_info *medium_to_load,
                             struct medium_switch_context *context);
static int dev_medium_switch_mount(struct lrs_dev *dev,
                                   struct media_info *medium_to_load,
                                   struct medium_switch_context *context);
static int dev_thread_init(struct lrs_dev *device);
static void sync_params_init(struct sync_params *params);

static inline long ms2sec(long ms)
{
    return ms / 1000;
}

static inline long ms2nsec(long ms)
{
    return (ms % 1000) * 1000000;
}

static const char *dev_request_kind(struct lrs_dev *dev)
{
    struct sub_request *subreq = dev->ld_sub_request;

    if (!subreq)
        return NULL;

    return pho_srl_request_kind_str(subreq->reqc->req);
}

int lrs_dev_hdl_init(struct lrs_dev_hdl *handle, enum rsc_family family)
{
    int rc;

    handle->ldh_devices = g_ptr_array_new();
    pthread_mutex_init(&handle->ldh_devices_remove_mutex, NULL);

    rc = get_cfg_sync_time_ms_value(family, &handle->sync_time_ms);
    if (rc)
        return rc;

    rc = get_cfg_sync_idle_ms_value(family, &handle->sync_idle_ms);
    if (rc)
        return rc;

    rc = get_cfg_sync_nb_req_value(family, &handle->sync_nb_req);
    if (rc)
        return rc;

    rc = get_cfg_sync_wsize_value(family, &handle->sync_wsize_kb);
    if (rc)
        return rc;

    return 0;
}

void lrs_dev_hdl_fini(struct lrs_dev_hdl *handle)
{
    g_ptr_array_unref(handle->ldh_devices);
}

#define DEV_STATS_NS    "dev"

int dev_stats_init(struct lrs_dev *dev)
{
    const struct pho_id *dev_id = lrs_dev_id(dev);
    char *tags;

    if (asprintf(&tags, "family=%s,device=%s", rsc_family2str(dev_id->family),
                 dev_id->name) == -1)
        return -ENOMEM;

    dev->stats.nb_mount = pho_stat_create(PHO_STAT_COUNTER, DEV_STATS_NS,
                                          "nb_mount", tags);
    dev->stats.nb_umount = pho_stat_create(PHO_STAT_COUNTER, DEV_STATS_NS,
                                           "nb_umount", tags);
    dev->stats.nb_load = pho_stat_create(PHO_STAT_COUNTER, DEV_STATS_NS,
                                         "nb_load", tags);
    dev->stats.nb_unload = pho_stat_create(PHO_STAT_COUNTER, DEV_STATS_NS,
                                           "nb_unload", tags);
    dev->stats.nb_format = pho_stat_create(PHO_STAT_COUNTER, DEV_STATS_NS,
                                           "nb_format", tags);
    dev->stats.requested_sync = pho_stat_create(PHO_STAT_COUNTER, DEV_STATS_NS,
                                                "requested_sync", tags);
    dev->stats.effective_sync = pho_stat_create(PHO_STAT_COUNTER, DEV_STATS_NS,
                                                "effective_sync", tags);
    dev->stats.mount_errors = pho_stat_create(PHO_STAT_COUNTER, DEV_STATS_NS,
                                              "mount_errors", tags);
    dev->stats.umount_errors = pho_stat_create(PHO_STAT_COUNTER, DEV_STATS_NS,
                                               "umount_errors", tags);
    dev->stats.load_errors = pho_stat_create(PHO_STAT_COUNTER, DEV_STATS_NS,
                                             "load_errors", tags);
    dev->stats.unload_errors = pho_stat_create(PHO_STAT_COUNTER, DEV_STATS_NS,
                                               "unload_errors", tags);
    dev->stats.format_errors = pho_stat_create(PHO_STAT_COUNTER, DEV_STATS_NS,
                                               "format_errors", tags);
    dev->stats.sync_errors = pho_stat_create(PHO_STAT_COUNTER, DEV_STATS_NS,
                                             "sync_errors", tags);
    dev->stats.tosync_count = pho_stat_create(PHO_STAT_GAUGE, DEV_STATS_NS,
                                              "tosync_count", tags);
    dev->stats.tosync_size = pho_stat_create(PHO_STAT_GAUGE, DEV_STATS_NS,
                                             "tosync_size", tags);
    dev->stats.tosync_extents = pho_stat_create(PHO_STAT_GAUGE, DEV_STATS_NS,
                                                "tosync_extents", tags);
    dev->stats.total_tosync_size = pho_stat_create(PHO_STAT_COUNTER,
                                                   DEV_STATS_NS,
                                                   "total_tosync_size", tags);
    dev->stats.total_tosync_extents = pho_stat_create(PHO_STAT_COUNTER,
                                                      DEV_STATS_NS,
                                                      "total_tosync_extents",
                                                      tags);
    dev->stats.nb_ongoing_io = pho_stat_create(PHO_STAT_GAUGE, DEV_STATS_NS,
                                               "nb_ongoing_io", tags);

    free(tags);
    return 0;
}

void dev_stats_destroy(struct lrs_dev *dev)
{
    pho_stat_destroy(&dev->stats.nb_mount);
    pho_stat_destroy(&dev->stats.nb_umount);
    pho_stat_destroy(&dev->stats.nb_load);
    pho_stat_destroy(&dev->stats.nb_unload);
    pho_stat_destroy(&dev->stats.nb_format);
    pho_stat_destroy(&dev->stats.requested_sync);
    pho_stat_destroy(&dev->stats.effective_sync);
    pho_stat_destroy(&dev->stats.mount_errors);
    pho_stat_destroy(&dev->stats.umount_errors);
    pho_stat_destroy(&dev->stats.load_errors);
    pho_stat_destroy(&dev->stats.unload_errors);
    pho_stat_destroy(&dev->stats.format_errors);
    pho_stat_destroy(&dev->stats.sync_errors);
    pho_stat_destroy(&dev->stats.tosync_count);
    pho_stat_destroy(&dev->stats.tosync_size);
    pho_stat_destroy(&dev->stats.tosync_extents);
    pho_stat_destroy(&dev->stats.total_tosync_size);
    pho_stat_destroy(&dev->stats.total_tosync_extents);
    pho_stat_destroy(&dev->stats.nb_ongoing_io);
}

static int lrs_dev_init_from_info(struct lrs_dev_hdl *handle,
                                  struct dev_info *info,
                                  struct lrs_dev **dev,
                                  struct lrs_sched *sched)
{
    int rc;

    ENTRY;

    *dev = xcalloc(1, sizeof(**dev));

    (*dev)->ld_dss_dev_info = dev_info_dup(info);
    if (!(*dev)->ld_dss_dev_info)
        GOTO(err_dev, rc = -ENOMEM);

    sync_params_init(&(*dev)->ld_sync_params);

    rc = dss_init(&(*dev)->ld_device_thread.dss);
    if (rc)
        GOTO(err_info, rc);

    (*dev)->ld_response_queue = sched->response_queue;
    (*dev)->ld_ongoing_format = &sched->ongoing_format;
    (*dev)->sched_req_queue = &sched->incoming;
    (*dev)->sched_retry_queue = &sched->retry_queue;
    (*dev)->ld_handle = handle;
    (*dev)->ld_sub_request = NULL;
    (*dev)->ld_mnt_path[0] = 0;
    (*dev)->ld_ongoing_io = g_hash_table_new_full(g_direct_hash, g_direct_equal,
                                                  NULL, g_free);
    (*dev)->ld_ongoing_partial_io_waiting_sync =
        g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);

    if ((*dev)->ld_dss_dev_info->rsc.model) {
        /* not every family has a model set */
        rc = lrs_dev_technology(*dev, &(*dev)->ld_technology);
        if (rc && rc != -ENODATA)
            /* Do not terminate the device thread if the model is not found in
             * the configuration. Only the fair_share algorithm needs it.
             */
            LOG_GOTO(err_dss, rc, "Failed to read device technology");

        rc = 0; /* -ENODATA is not an error here */
    }

    rc = dss_device_health(&(*dev)->ld_device_thread.dss,
                           &(*dev)->ld_dss_dev_info->rsc.id,
                           max_health(),
                           &(*dev)->ld_dss_dev_info->health);
    if (rc)
        GOTO(err_techno, rc);

    rc = dev_stats_init(*dev);
    if (rc)
        GOTO(err_techno, rc);

    rc = dev_thread_init(*dev);
    if (rc)
        GOTO(err_techno, rc);

    g_ptr_array_add(handle->ldh_devices, *dev);

    /* Explicitly initialize to NULL so that lrs_dev_info_clean can call cleanup
     * functions.
     */
    (*dev)->ld_dss_media_info = NULL;
    (*dev)->ld_sys_dev_state.lds_model = NULL;
    (*dev)->ld_sys_dev_state.lds_serial = NULL;

    return 0;

err_techno:
    free((void *)(*dev)->ld_technology);
err_dss:
    dss_fini(&(*dev)->ld_device_thread.dss);
err_info:
    g_ptr_array_free((*dev)->ld_sync_params.tosync_array, true);
    dev_info_free((*dev)->ld_dss_dev_info, 1);
err_dev:
    free(*dev);

    return rc;
}

/* sub_request_free can be used as glib callback */
void sub_request_free(struct sub_request *sub_req)
{
    if (!sub_req)
        return;

    sched_req_free(sub_req->reqc);
    free(sub_req);
}

static void sub_request_free_wrapper(gpointer sub_req, gpointer _null_user_data)
{
    (void)_null_user_data;

    sub_request_free((struct sub_request *)sub_req);
}

static void lrs_dev_info_clean(struct lrs_dev *dev)
{
    free((void *)dev->ld_technology);
    lrs_medium_release(dev->ld_dss_media_info);
    dev->ld_dss_media_info = NULL;

    ldm_dev_state_fini(&dev->ld_sys_dev_state);

    g_ptr_array_foreach(dev->ld_sync_params.tosync_array,
                        sub_request_free_wrapper, NULL);
    g_ptr_array_unref(dev->ld_sync_params.tosync_array);
    sub_request_free(dev->ld_sub_request);
    g_hash_table_unref(dev->ld_ongoing_io);
    g_hash_table_unref(dev->ld_ongoing_partial_io_waiting_sync);
    dev_info_free(dev->ld_dss_dev_info, 1);
    dss_fini(&dev->ld_device_thread.dss);
    dev_stats_destroy(dev);

    free(dev);
}

/**
 * Sync the in-memory lock info of a device with the DSS lock row that was
 * just taken for it. The device info was read from the DSS before the lock
 * was taken and does not reflect this ownership: without this sync,
 * dev_cleanup_on_error() would leave the lock row behind if the device
 * thread dies before reaching a terminal state, and the device could not be
 * re-added until the daemon is restarted.
 */
static void dev_get_lock_info(struct lrs_sched *sched, struct lrs_dev *dev)
{
    const struct pho_id *dev_id = lrs_dev_id(dev);
    int rc;

    pho_lock_clean(&dev->ld_dss_dev_info->lock);
    rc = dss_lock_status(&sched->sched_thread.dss, DSS_DEVICE,
                         dev->ld_dss_dev_info, 1, &dev->ld_dss_dev_info->lock);
    if (rc == -ENOLCK)
        /* the lock row was just taken and has already been removed */
        return;
    if (rc)
        pho_error(rc,
                  "unable to get DSS lock status of device (family '%s', name "
                  "'%s', library '%s'), its lock will not be released on "
                  "device error",
                  rsc_family2str(dev_id->family), dev_id->name,
                  dev_id->library);
}

int lrs_dev_hdl_add(struct lrs_sched *sched,
                    struct lrs_dev_hdl *handle,
                    const char *name, const char *library)
{
    struct dev_info *dev_list = NULL;
    struct dss_filter filter;
    struct lrs_dev *dev;
    int dev_count = 0;
    int rc;

    rc = dss_filter_build(&filter,
                          "{\"$AND\": ["
                          "  {\"DSS::DEV::host\": \"%s\"},"
                          "  {\"DSS::DEV::family\": \"%s\"},"
                          "  {\"DSS::DEV::serial\": \"%s\"},"
                          "  {\"DSS::DEV::library\": \"%s\"},"
                          "  {\"DSS::DEV::adm_status\": \"%s\"}"
                          "]}",
                          sched->lock_handle.lock_hostname,
                          rsc_family2str(sched->family),
                          name, library,
                          rsc_adm_status2str(PHO_RSC_ADM_ST_UNLOCKED));
    if (rc)
        return rc;

    rc = dss_device_get(&sched->sched_thread.dss, &filter, &dev_list,
                        &dev_count, NULL);
    dss_filter_free(&filter);
    if (rc)
        return rc;

    if (dev_count == 0) {
        pho_info("Device (family '%s', name '%s', library '%s') not found: "
                 "check device status and host",
                 rsc_family2str(sched->family), name, library);
        rc = -ENXIO;
        goto free_list;
    }

    rc = lrs_dev_init_from_info(handle, dev_list, &dev, sched);
    if (rc)
        goto free_list;

    rc = dss_lock_take_ownership(&sched->sched_thread.dss, DSS_DEVICE, dev_list,
                                 dev_count);
    if (rc)
        lrs_dev_hdl_del(handle, handle->ldh_devices->len - 1, rc, sched);
    else
        dev_get_lock_info(sched, dev);

free_list:
    dss_res_free(dev_list, dev_count);
    return rc;
}

int lrs_dev_hdl_del(struct lrs_dev_hdl *handle, int index, int rc,
                    struct lrs_sched *sched)
{
    struct lrs_dev *dev;

    if (index >= handle->ldh_devices->len)
        return -ERANGE;

    MUTEX_LOCK(&handle->ldh_devices_remove_mutex);
    dev = (struct lrs_dev *)g_ptr_array_remove_index_fast(handle->ldh_devices,
                                                          index);
    MUTEX_UNLOCK(&handle->ldh_devices_remove_mutex);

    thread_signal_stop_on_error(&dev->ld_device_thread, rc);
    rc = thread_wait_end(&dev->ld_device_thread);
    if (rc < 0)
        pho_error(rc,
                  "device thread (family '%s', name '%s', library '%s') "
                  "terminated with error",
                  rsc_family2str(dev->ld_dss_dev_info->rsc.id.family),
                  dev->ld_dss_dev_info->rsc.id.name,
                  dev->ld_dss_dev_info->rsc.id.library);

    io_sched_remove_device(&sched->io_sched_hdl, dev);
    lrs_dev_info_clean(dev);

    return 0;
}

int lrs_dev_hdl_trydel(struct lrs_dev_hdl *handle, int index,
                       struct lrs_sched *sched)
{
    struct timespec wait_for_fast_del = {
        .tv_sec = 0,
        .tv_nsec = 100000000
    };
    int *threadrc = NULL;
    struct timespec now;
    struct lrs_dev *dev;
    int rc;

    if (index >= handle->ldh_devices->len)
        return -ERANGE;

    dev = lrs_dev_hdl_get(handle, index);
    thread_signal_stop(&dev->ld_device_thread);

    rc = clock_gettime(CLOCK_REALTIME, &now);
    if (rc) {
        rc = pthread_tryjoin_np(dev->ld_device_thread.tid,
                                (void **)&threadrc);
    } else {
        struct timespec deadline;

        deadline = add_timespec(&now, &wait_for_fast_del);
        rc = pthread_timedjoin_np(dev->ld_device_thread.tid,
                                  (void **)&threadrc, &deadline);
    }

    if (rc == EBUSY || rc == ETIMEDOUT)
        return -EAGAIN;
    if (rc)
        return -rc;

    if (*threadrc < 0)
        pho_error(*threadrc,
                  "device thread (family '%s', name '%s', library '%s') "
                  "terminated with error",
                  rsc_family2str(dev->ld_dss_dev_info->rsc.id.family),
                  dev->ld_dss_dev_info->rsc.id.name,
                  dev->ld_dss_dev_info->rsc.id.library);

    MUTEX_LOCK(&handle->ldh_devices_remove_mutex);
    g_ptr_array_remove_fast(handle->ldh_devices, dev);
    MUTEX_UNLOCK(&handle->ldh_devices_remove_mutex);
    io_sched_remove_device(&sched->io_sched_hdl, dev);
    lrs_dev_info_clean(dev);

    return 0;
}

int lrs_dev_hdl_retrydel(struct lrs_dev_hdl *handle, struct lrs_dev *dev,
                         struct lrs_sched *sched)
{
    int *threadrc;
    int rc;

    rc = pthread_tryjoin_np(dev->ld_device_thread.tid, (void **)&threadrc);

    if (rc == EBUSY)
        return -EAGAIN;
    if (rc)
        return -rc;

    if (*threadrc < 0)
        pho_error(*threadrc, "device thread '%s' terminated with error",
                  dev->ld_dss_dev_info->rsc.id.name);

    MUTEX_LOCK(&handle->ldh_devices_remove_mutex);
    g_ptr_array_remove_fast(handle->ldh_devices, dev);
    MUTEX_UNLOCK(&handle->ldh_devices_remove_mutex);
    io_sched_remove_device(&sched->io_sched_hdl, dev);
    lrs_dev_info_clean(dev);

    return 0;
}

int lrs_dev_hdl_load(struct lrs_sched *sched, struct lrs_dev_hdl *handle)
{
    struct dev_info *dev_list = NULL;
    int dev_count = 0;
    int rc;
    int i;

    /* get all admin unlocked devices from DB for the given family */
    rc = dss_get_usable_devices(&sched->sched_thread.dss, sched->family,
                                sched->lock_handle.lock_hostname,
                                &dev_list, &dev_count);
    if (rc)
        return rc;

    for (i = 0; i < dev_count; i++) {
        struct lrs_dev *dev;
        int rc2;

        rc2 = lrs_dev_init_from_info(handle, &dev_list[i], &dev, sched);
        if (rc2) {
            rc = rc ? : rc2;
            continue;
        }

        rc2 = dss_lock_take_ownership(&sched->sched_thread.dss,
                                      DSS_DEVICE, &dev_list[i], 1);
        if (rc2) {
            lrs_dev_hdl_del(handle, handle->ldh_devices->len - 1, rc2, sched);
            rc = rc ? : rc2;
            continue;
        }

        dev_get_lock_info(sched, dev);
    }

    if (handle->ldh_devices->len == 0)
        rc = -ENXIO;

    dss_res_free(dev_list, dev_count);
    return rc;
}

void lrs_dev_hdl_clear(struct lrs_dev_hdl *handle, struct lrs_sched *sched)
{
    int rc;
    int i;

    for (i = 0; i < handle->ldh_devices->len; i++) {
        struct lrs_dev *dev;

        dev = (struct lrs_dev *)g_ptr_array_index(handle->ldh_devices, i);
        thread_signal_stop(&dev->ld_device_thread);
    }

    for (i = handle->ldh_devices->len - 1; i >= 0; i--) {
        struct lrs_dev *dev;

        dev = (struct lrs_dev *)g_ptr_array_remove_index(handle->ldh_devices,
                                                         i);
        rc = thread_wait_end(&dev->ld_device_thread);
        if (rc < 0)
            pho_error(rc,
                      "device thread (family '%s', name '%s', library '%s') "
                      "terminated with error",
                      rsc_family2str(dev->ld_dss_dev_info->rsc.id.family),
                      dev->ld_dss_dev_info->rsc.id.name,
                      dev->ld_dss_dev_info->rsc.id.library);
        io_sched_remove_device(&sched->io_sched_hdl, dev);
        lrs_dev_info_clean(dev);
    }
}

struct lrs_dev *lrs_dev_hdl_get(struct lrs_dev_hdl *handle, int index)
{
    return g_ptr_array_index(handle->ldh_devices, index);
}

static void sync_params_init(struct sync_params *params)
{
    params->tosync_array = g_ptr_array_new();
    params->oldest_tosync.tv_sec = 0;
    params->oldest_tosync.tv_nsec = 0;
    params->newest_tosync.tv_sec = 0;
    params->newest_tosync.tv_nsec = 0;
    params->tosync_size = 0;
    params->tosync_nb_extents = 0;
    params->groupings_to_update = false;
}

static const struct timespec MINSLEEP = {
    .tv_sec = 0,
    .tv_nsec = 10000000, /* 10 ms */
};

/* Whether the inactivity threshold is configured for \p handle: a zero value
 * disables the criterion.
 */
static bool sync_idle_threshold_set(const struct lrs_dev_hdl *handle)
{
    return handle->sync_idle_ms.tv_sec != 0 ||
           handle->sync_idle_ms.tv_nsec != 0;
}

static int compute_wakeup_date(struct lrs_dev *dev, struct timespec *date)
{
    struct timespec *oldest_tosync = &dev->ld_sync_params.oldest_tosync;
    struct timespec *newest_tosync = &dev->ld_sync_params.newest_tosync;
    struct timespec idle_wakeup;
    struct timespec diff;
    struct timespec now;
    int rc;

    rc = clock_gettime(CLOCK_REALTIME, &now);
    if (rc)
        LOG_RETURN(-errno, "clock_gettime: unable to get CLOCK_REALTIME");

    if (oldest_tosync->tv_sec == 0 && oldest_tosync->tv_nsec == 0) {
        *date = add_timespec(&now, &dev->ld_handle->sync_time_ms);
    } else {
        *date = add_timespec(oldest_tosync, &dev->ld_handle->sync_time_ms);

        /* Wake up at the inactivity deadline too, to synchronize as soon
         * as no release was received for sync_idle_ms, without waiting
         * for sync_time_ms on the oldest pending release.
         */
        if (sync_idle_threshold_set(dev->ld_handle)) {
            idle_wakeup = add_timespec(newest_tosync,
                                       &dev->ld_handle->sync_idle_ms);
            if (cmp_timespec(&idle_wakeup, date) == -1)
                *date = idle_wakeup;
        }

        diff = diff_timespec(date, &now);
        if (cmp_timespec(&diff, &MINSLEEP) == -1)
            *date = add_timespec(&MINSLEEP, &now);
    }

    return 0;
}

/* On success, it returns:
 * - ETIMEDOUT  the thread received no signal before the timeout
 * - 0          the thread received a signal
 *
 * Negative error codes reported by this function are fatal for the thread.
 */
static int dev_wait_for_signal(struct lrs_dev *dev)
{
    struct timespec time;
    int rc;

    /* Need a mutex because the lrs main thread can update the
     * ls_sync_params.oldest_tosync value
     */
    MUTEX_LOCK(&dev->ld_mutex);
    rc = compute_wakeup_date(dev, &time);
    MUTEX_UNLOCK(&dev->ld_mutex);
    if (rc)
        return rc;

    return thread_signal_timed_wait(&dev->ld_device_thread, &time);
}

void queue_release_response(struct tsqueue *response_queue,
                            struct req_container *reqc)
{
    struct tosync_medium *tosync_media = reqc->params.release.tosync_media;
    size_t n_tosync_media = reqc->params.release.n_tosync_media;
    struct resp_container *respc = NULL;
    pho_resp_release_t *resp_release;
    size_t i;

    respc = xmalloc(sizeof(*respc));
    respc->socket_id = reqc->socket_id;
    respc->resp = xmalloc(sizeof(*respc->resp));

    pho_srl_response_release_alloc(respc->resp, n_tosync_media);

    /* Build the answer */
    respc->resp->req_id = reqc->req->id;
    resp_release = respc->resp->release;
    for (i = 0; i < n_tosync_media; i++) {
        resp_release->med_ids[i]->family = tosync_media[i].medium.family;
        resp_release->med_ids[i]->name =
            xstrdup_safe(tosync_media[i].medium.name);
        resp_release->med_ids[i]->library =
            xstrdup_safe(tosync_media[i].medium.library);
    }

    resp_release->partial = reqc->req->release->partial;
    resp_release->kind = reqc->req->release->kind;

    tsqueue_push(response_queue, respc);
}

/* This function MUST be called with a lock on \p req */
bool is_request_tosync_ended(struct req_container *req)
{
    size_t i;

    for (i = 0; i < req->params.release.n_tosync_media; i++)
        if (req->params.release.tosync_media[i].status == SUB_REQUEST_TODO)
            return false;

    return true;
}

static void set_tosync_stats(struct dev_stats *stats,
                             struct sync_params *sync_params)
{
    pho_stat_set(stats->tosync_count, sync_params->tosync_array->len);
    pho_stat_set(stats->tosync_size, sync_params->tosync_size);
    pho_stat_set(stats->tosync_extents, sync_params->tosync_nb_extents);
}

/* Flush the given sync requests with the given return code: mark them done
 * or in error, queue the corresponding client responses and free them.
 *
 * Must be called with a lock on \p dev .
 */
static void flush_tosync_array(struct lrs_dev *dev, GPtrArray *tosync_array,
                               int rc)
{
    while (tosync_array->len) {
        struct sub_request *req = tosync_array->pdata[tosync_array->len - 1];
        struct tosync_medium *tosync_medium =
            &req->reqc->params.release.tosync_media[req->medium_index];
        bool should_send_error = false;
        bool is_tosync_ended = false;

        g_ptr_array_remove_index(tosync_array, tosync_array->len - 1);

        MUTEX_LOCK(&req->reqc->mutex);

        if (!rc) {
            tosync_medium->status = SUB_REQUEST_DONE;
        } else {
            if (!req->reqc->params.release.rc) {
                /* this is the first ERROR of this request */
                req->reqc->params.release.rc = rc;
                should_send_error = true;
            }

            tosync_medium->status = SUB_REQUEST_ERROR;
        }

        is_tosync_ended = is_request_tosync_ended(req->reqc);

        if (req->reqc->req->release->partial) {
            if (!req->reqc->params.release.rc) {
                move_ongoing_io(dev->ld_ongoing_partial_io_waiting_sync,
                                dev->ld_ongoing_io, req->reqc->socket_id);
            } else {
                dev_clean_io(dev, req->reqc->socket_id);
            }
        }

        MUTEX_UNLOCK(&req->reqc->mutex);

        if (should_send_error)
            queue_error_response(dev->ld_response_queue, rc, req->reqc);

        if (is_tosync_ended) {
            if (!req->reqc->params.release.rc) {
                queue_release_response(dev->ld_response_queue, req->reqc);
            }
        } else {
            req->reqc = NULL;   /* only the last device free reqc */
        }

        sub_request_free(req);
    }
}

/* Flush the pending sync requests with the given return code and reset the
 * pending synchronization parameters.
 *
 * Must be called with a lock on \p dev .
 */
static void flush_and_reset_tosync(struct lrs_dev *dev, int rc)
{
    flush_tosync_array(dev, dev->ld_sync_params.tosync_array, rc);

    /* sync operation acknowledgement */
    dev->ld_sync_params.tosync_size = 0;
    dev->ld_sync_params.tosync_nb_extents = 0;
    dev->ld_sync_params.oldest_tosync.tv_sec = 0;
    dev->ld_sync_params.oldest_tosync.tv_nsec = 0;
    dev->ld_sync_params.newest_tosync.tv_sec = 0;
    dev->ld_sync_params.newest_tosync.tv_nsec = 0;
    dev->ld_sync_params.groupings_to_update = false;
    dev->ld_needs_sync = false;
    dev->ld_sync_blocking = false;

    /* Update statistics */
    set_tosync_stats(&dev->stats, &dev->ld_sync_params);
}

static void clean_tosync_array(struct lrs_dev *dev, int rc)
{
    MUTEX_LOCK(&dev->ld_mutex);

    flush_and_reset_tosync(dev, rc);

    MUTEX_UNLOCK(&dev->ld_mutex);
}

static inline void update_oldest_tosync(struct timespec *oldest_to_update,
                                         struct timespec candidate)
{
    if ((oldest_to_update->tv_sec == 0 && oldest_to_update->tv_nsec == 0) ||
        is_older_or_equal(candidate, *oldest_to_update))
        *oldest_to_update = candidate;
}

static inline void update_newest_tosync(struct timespec *newest_to_update,
                                        struct timespec candidate)
{
    if ((newest_to_update->tv_sec == 0 && newest_to_update->tv_nsec == 0) ||
        is_older_or_equal(*newest_to_update, candidate))
        *newest_to_update = candidate;
}

static int tosync_rc(struct req_container *reqc, int index)
{
    return reqc->params.release.tosync_media[index].client_rc;
}

void push_new_sync_to_device(struct lrs_dev *dev, struct req_container *reqc,
                             size_t medium_index)
{
    const char *sync_grouping =
        reqc->req->release->media[medium_index]->grouping;
    struct sync_params *sync_params = &dev->ld_sync_params;
    struct string_array *dev_medium_groupings;

    struct sub_request *req_tosync;

    ENTRY;

    if (dev->ld_dss_dev_info->rsc.id.family == PHO_RSC_DIR &&
        !PHO_CFG_GET_BOOL(cfg_lrs, PHO_CFG_LRS, grouping_on_dir, false))
        sync_grouping = NULL;

    pho_stat_incr(dev->stats.requested_sync, 1);

    req_tosync = xmalloc(sizeof(*req_tosync));
    req_tosync->reqc = reqc;
    req_tosync->medium_index = medium_index;

    if (tosync_rc(reqc, medium_index) != 0)
        dev->ld_last_client_rc = tosync_rc(reqc, medium_index);

    g_ptr_array_add(sync_params->tosync_array, req_tosync);
    sync_params->tosync_size +=
        reqc->params.release.tosync_media[medium_index].written_size;
    sync_params->tosync_nb_extents +=
        reqc->params.release.tosync_media[medium_index].nb_extents_written;
    update_oldest_tosync(&sync_params->oldest_tosync, reqc->received_at);
    update_newest_tosync(&sync_params->newest_tosync, reqc->received_at);

    /* Update statistics */
    set_tosync_stats(&dev->stats, sync_params);

    /* Set ld_needs_sync to true to avoid waiting until the threshold are
     * exceeded when we receive a partial release.
     */
    if (reqc->req->release->partial)
        dev->ld_needs_sync = true;

    dev_medium_groupings = &dev->ld_dss_media_info->groupings;
    if (sync_grouping && !string_exists(dev_medium_groupings, sync_grouping)) {
        string_array_add(dev_medium_groupings, sync_grouping);
        sync_params->groupings_to_update = true;
    }

    thread_signal(&dev->ld_device_thread);
}

/**
 * update the dev->ld_sync_params.oldest_tosync and newest_tosync by scrolling
 * the tosync_array
 *
 * This function must be called with a lock on \p dev .
 */
static void update_queue_tosync_dates(struct lrs_dev *dev)
{
    GPtrArray *tosync_array = dev->ld_sync_params.tosync_array;
    guint i;

    dev->ld_sync_params.oldest_tosync.tv_sec = 0;
    dev->ld_sync_params.oldest_tosync.tv_nsec = 0;
    dev->ld_sync_params.newest_tosync.tv_sec = 0;
    dev->ld_sync_params.newest_tosync.tv_nsec = 0;

    for (i = 0; i < tosync_array->len; i++) {
        struct sub_request *req_tosync = tosync_array->pdata[i];

        update_oldest_tosync(&dev->ld_sync_params.oldest_tosync,
                             req_tosync->reqc->received_at);
        update_newest_tosync(&dev->ld_sync_params.newest_tosync,
                             req_tosync->reqc->received_at);
    }
}

/** remove from tosync_array when error occurs on other device */
static void remove_canceled_sync(struct lrs_dev *dev)
{
    GPtrArray *tosync_array = dev->ld_sync_params.tosync_array;
    bool need_dates_update = false;
    int i;

    MUTEX_LOCK(&dev->ld_mutex);
    for (i = tosync_array->len - 1; i >= 0; i--) {
        struct sub_request *req_tosync = tosync_array->pdata[i];
        bool is_tosync_ended = false;

        MUTEX_LOCK(&req_tosync->reqc->mutex);

        if (req_tosync->reqc->params.release.rc) {
            struct release_params *release_params;
            struct tosync_medium *tosync_medium;

            g_ptr_array_remove_index_fast(tosync_array, i);
            release_params = &req_tosync->reqc->params.release;
            tosync_medium =
                &release_params->tosync_media[req_tosync->medium_index];

            dev->ld_sync_params.tosync_nb_extents -=
                tosync_medium->nb_extents_written;
            dev->ld_sync_params.tosync_size -= tosync_medium->written_size;

            need_dates_update = true;

            tosync_medium->status = SUB_REQUEST_CANCEL;
            is_tosync_ended = is_request_tosync_ended(req_tosync->reqc);

            /* No sync will run for this canceled medium: clean the waiting
             * IO of a partial release, as flush_tosync_array does on error.
             * Full releases are already cleaned at reception.
             */
            if (req_tosync->reqc->req->release->partial)
                dev_clean_io(dev, req_tosync->reqc->socket_id);
        }

        MUTEX_UNLOCK(&req_tosync->reqc->mutex);

        if (is_tosync_ended)
            sub_request_free(req_tosync);
    }

    if (need_dates_update)
        update_queue_tosync_dates(dev);

    /* Update statistics */
    set_tosync_stats(&dev->stats, &dev->ld_sync_params);

    MUTEX_UNLOCK(&dev->ld_mutex);
}

static void check_needs_sync(struct lrs_dev_hdl *handle, struct lrs_dev *dev)
{
    struct sync_params *sync_params = &dev->ld_sync_params;
    GPtrArray *tosync_array = sync_params->tosync_array;
    bool sync_blocking;
    bool needs_sync;
    guint i;

    MUTEX_LOCK(&dev->ld_mutex);

    needs_sync = tosync_array->len > 0 &&
                 (tosync_array->len >= handle->sync_nb_req ||
                  is_past(add_timespec(&sync_params->oldest_tosync,
                                       &handle->sync_time_ms)) ||
                  (sync_idle_threshold_set(handle) &&
                   is_past(add_timespec(&sync_params->newest_tosync,
                                        &handle->sync_idle_ms))) ||
                  sync_params->tosync_size >= handle->sync_wsize_kb);

    /* A partial release requires an immediate sync, so that the client can
     * resume its IO on a synchronized medium without waiting for the
     * thresholds.
     */
    for (i = 0; i < tosync_array->len && !needs_sync; i++) {
        struct sub_request *req_tosync = tosync_array->pdata[i];

        needs_sync = req_tosync->reqc->req->release->partial;
    }

    /* Trigger a sync on error. We won't do a sync but the status of the
     * device and medium will be updated accordingly by dev_sync. On client
     * error, LRS shutdown or device thread stop, this blocks the scheduling
     * of new IOs even when the medium sync is parallel.
     */
    sync_blocking = (!running && tosync_array->len > 0) ||
                    (thread_is_stopping(&dev->ld_device_thread) &&
                     tosync_array->len > 0) ||
                    dev->ld_last_client_rc != 0;

    dev->ld_needs_sync = needs_sync || sync_blocking;
    dev->ld_sync_blocking = sync_blocking;

    MUTEX_UNLOCK(&dev->ld_mutex);
}

/* called with a lock on \p dev */
int medium_sync(struct lrs_dev *dev)
{
    struct media_info *media_info = dev->ld_dss_media_info;
    const char *fsroot = dev->ld_mnt_path;
    struct io_adapter_module *ioa;
    struct dss_handle *dss;
    struct pho_log log;
    int rc;

    ENTRY;

    pho_stat_incr(dev->stats.effective_sync, 1);

    rc = get_io_adapter(media_info->fs.type, &ioa);
    if (rc)
        LOG_RETURN(rc, "No suitable I/O adapter for filesystem type: '%s'",
                   fs_type2str(media_info->fs.type));

    dss = &dev->ld_device_thread.dss;
    init_pho_log(&log, &dev->ld_dss_dev_info->rsc.id,
                 &dev->ld_dss_media_info->rsc.id, PHO_LTFS_SYNC);

    rc = ioa_medium_sync(ioa, fsroot, &log.message);
    emit_log_after_action(dss, &log, PHO_LTFS_SYNC, rc);

    pho_debug("sync: medium=%s rc=%d", media_info->rsc.id.name, rc);
    if (rc) {
        pho_stat_incr(dev->stats.sync_errors, 1);
        LOG_RETURN(rc, "Cannot flush media at: %s", fsroot);
    }

    return 0;
}

/* Read the tags xattr of the label file, through the io adapter of the
 * medium. *tags is set to the current value of the xattr, in the DSS
 * encoding, or to NULL when the xattr is not set yet.
 */
static int label_file_tags_get(const struct io_adapter_module *ioa,
                               const char *mnt_path, const char *label_name,
                               char **tags)
{
    struct pho_io_descr iod = {0};
    struct pho_ext_loc loc = {0};
    struct extent extent = {0};
    const char *value;
    int rc;

    extent.address.buff = (char *)label_name;
    extent.address.size = strlen(label_name);
    loc.root_path = (char *)mnt_path;
    loc.extent = &extent;
    loc.addr_type = PHO_ADDR_PATH;

    iod.iod_loc = &loc;
    iod.iod_fd = -1;
    iod.iod_flags = PHO_IO_MD_ONLY;
    pho_attr_set(&iod.iod_attrs, PHO_EA_TAGS_NAME, "");

    rc = ioa_get(ioa, NULL, &iod);
    if (rc)
        return rc;

    value = pho_attr_get(&iod.iod_attrs, PHO_EA_TAGS_NAME);
    *tags = value ? xstrdup(value) : NULL;

    pho_attrs_free(&iod.iod_attrs);
    return 0;
}

/* Write the tags xattr of the label file, through the io adapter of the
 * medium. The label file must exist.
 */
static int label_file_tags_set(const struct io_adapter_module *ioa,
                               const char *mnt_path, const char *label_name,
                               const char *tags)
{
    struct pho_io_descr iod = {0};
    char *label_path = NULL;
    int rc;
    int fd;

    rc = asprintf(&label_path, "%s/%s", mnt_path, label_name);
    if (rc < 0)
        return -ENOMEM;

    fd = open(label_path, O_WRONLY);
    if (fd < 0) {
        rc = -errno;
        goto out_free;
    }

    rc = iod_from_fd(ioa, &iod, fd);
    if (rc == 0) {
        /* the xattr may already exist on the label file */
        iod.iod_flags = PHO_IO_REPLACE;
        pho_attr_set(&iod.iod_attrs, PHO_EA_TAGS_NAME, tags);
        rc = ioa_set_md(ioa, NULL, &iod);
    }

    ioa_close(ioa, &iod);
    pho_attrs_free(&iod.iod_attrs);

out_free:
    free(label_path);
    return rc;
}

/**
 * Best effort to persist the tags of the medium on the xattrs of its label
 * file, so that they survive a database loss and are rebuilt by
 * 'phobos media import'. Never fails: errors are only logged.
 *
 * The tags are re-read from the DSS, as they are edited there (phobos
 * media update), not through the LRS. The xattr is read and written
 * through the io adapter of the medium, and it is left untouched when it
 * already holds the same tags, to avoid a useless LTFS index write. The
 * label file is created at format: a medium formatted before that has
 * none, and is skipped.
 */
static void medium_sync_tags(struct lrs_dev *dev)
{
    struct media_info *media_info = dev->ld_dss_media_info;
    const struct pho_id *med_id = &media_info->rsc.id;
    struct string_array xattr_tags = {0};
    struct io_adapter_module *ioa;
    const char *label_name;
    char *tags_json = NULL;
    char *xattr = NULL;
    int rc;

    if (med_id->family != PHO_RSC_DIR && med_id->family != PHO_RSC_TAPE)
        return;

    rc = get_io_adapter(media_info->fs.type, &ioa);
    if (rc) {
        pho_error(rc, "No suitable I/O adapter for filesystem type: '%s'",
                  fs_type2str(media_info->fs.type));
        goto out;
    }

    label_name = PHO_MEDIA_LABEL_FILE;
    rc = label_file_tags_get(ioa, dev->ld_mnt_path, label_name, &xattr);
    if (rc == -ENOENT) {
        /* the dirs formatted before the unification of the label file
         * name carry its former name
         */
        label_name = PHO_MEDIA_LABEL_LEGACY;
        rc = label_file_tags_get(ioa, dev->ld_mnt_path, label_name, &xattr);
        if (rc == -ENOENT) {
            /* the medium was formatted before the label file was created
             * at format: there is nothing to persist the tags on
             */
            pho_verb("No label file on medium " FMT_PHO_ID ": skipping the "
                     "tags sync", PHO_ID(*med_id));
            goto out;
        }
    }
    if (rc) {
        pho_error(rc, "Could not get the tags xattr of the label file of "
                      "medium " FMT_PHO_ID, PHO_ID(*med_id));
        goto out;
    }

    if (xattr) {
        rc = dss_string_array_decode(&xattr_tags, xattr);
        if (rc) {
            pho_error(rc, "Could not parse the tags xattr of the label file "
                          "of medium " FMT_PHO_ID ": '%s'",
                      PHO_ID(*med_id), xattr);
            goto out;
        }

        if (string_array_eq(&media_info->tags, &xattr_tags))
            goto out;
    } else if (media_info->tags.count == 0) {
        /* nothing to persist: writing an empty tags xattr would only
         * cost a useless LTFS index write
         */
        goto out;
    }
    /* tags to persist on a medium that carries no xattr yet, or different
     * tags: write the DSS tags
     */

    tags_json = dss_string_array_encode(&media_info->tags);
    if (!tags_json) {
        pho_error(-ENOMEM, "Could not encode the tags of medium "
                           FMT_PHO_ID, PHO_ID(*med_id));
        goto out;
    }

    rc = label_file_tags_set(ioa, dev->ld_mnt_path, label_name, tags_json);
    if (rc == -EROFS) {
        /* a read-only mount, e.g. a write-protected tape, cannot take the
         * xattr: retried at its next writable mount
         */
        pho_verb("Read-only mount of medium " FMT_PHO_ID ": skipping the "
                 "tags sync", PHO_ID(*med_id));
        goto out;
    }
    if (rc)
        pho_error(rc, "Could not set the tags xattr on the label file of "
                      "medium " FMT_PHO_ID, PHO_ID(*med_id));

out:
    string_array_free(&xattr_tags);
    free(tags_json);
    free(xattr);
}

/** Update media_info stats and push its new state to the DSS. Called with a
 * lock on \p dev.
 */
static int lrs_dev_media_update(struct lrs_dev *dev, size_t size_written,
                                int media_rc, long long nb_new_obj,
                                bool groupings_to_update)
{
    struct media_info *media_info = dev->ld_dss_media_info;
    struct dss_handle *dss = &dev->ld_device_thread.dss;
    const char *fsroot = dev->ld_mnt_path;
    struct ldm_fs_space space = {0};
    struct fs_adapter_module *fsa;
    uint64_t fields = 0;
    int rc2, rc = 0;

    if (media_info->fs.status == PHO_FS_STATUS_EMPTY && !media_rc) {
        media_info->fs.status = PHO_FS_STATUS_USED;
        fields |= FS_STATUS;
    }

    rc2 = get_fs_adapter(media_info->fs.type, &fsa);
    if (rc2) {
        rc = rc ? : rc2;
        pho_error(rc2,
                  "Invalid filesystem type for '%s' (database may be "
                  "corrupted)", fsroot);
        pho_error(rc2,
                  "setting medium (family '%s', name '%s', library '%s') to "
                  "failed", rsc_family2str(media_info->rsc.id.family),
                  media_info->rsc.id.name, media_info->rsc.id.library);
        media_info->rsc.adm_status = PHO_RSC_ADM_ST_FAILED;
        fields |= ADM_STATUS;
    } else {
        struct pho_log log;

        init_pho_log(&log, &dev->ld_dss_dev_info->rsc.id,
                     &dev->ld_dss_media_info->rsc.id, PHO_LTFS_DF);

        rc2 = ldm_fs_df(fsa, fsroot, &space, &log.message);
        emit_log_after_action(dss, &log, PHO_LTFS_DF, rc2);
        if (rc2) {
            rc = rc ? : rc2;
            pho_error(rc2, "Cannot retrieve media usage information");
            pho_error(rc2,
                      "setting medium (family '%s', name '%s', library '%s') "
                      "to failed", rsc_family2str(media_info->rsc.id.family),
                      media_info->rsc.id.name, media_info->rsc.id.library);
            media_info->rsc.adm_status = PHO_RSC_ADM_ST_FAILED;
            fields |= ADM_STATUS;
        } else {
            media_info->stats.phys_spc_used = space.spc_used;
            media_info->stats.phys_spc_free = space.spc_avail;
            fields |= PHYS_SPC_USED | PHYS_SPC_FREE;
        }
    }

    media_update_status_and_stats(media_info, media_rc, size_written,
                                  nb_new_obj, &fields);

    if (groupings_to_update)
        fields |= GROUPINGS;

    /* TODO update nb_load and nb_errors */

    assert(fields);
    rc2 = dss_media_update(dss, media_info, media_info, 1, fields);
    if (rc2)
        rc = rc ? : rc2;

    return rc;
}

/* Sync dev, update the media in the DSS, and flush the synchronized
 * tosync requests.
 *
 * The device lock is held during the whole operation, whatever the family
 * of the device: the scheduler and the communication thread must not run
 * against the device until its medium state is synchronized and committed
 * to the DSS, or they would skip this medium (it is not schedulable while
 * ld_needs_sync is set) and spread the writes elsewhere, defeating the
 * scheduling policies (e.g. fifo_max_write_per_grouping). The releases
 * received meanwhile remain pending: pushed under the device lock, they
 * wait for the end of this sync and are synchronized by the next one.
 */
static int dev_sync(struct lrs_dev *dev)
{
    struct sync_params *sync_params = &dev->ld_sync_params;
    int client_rc;
    int rc = 0;
    int rc2;

    MUTEX_LOCK(&dev->ld_mutex);

    /* Consume the last client error: it will be propagated to the
     * synchronized requests and to the medium state below. An error
     * received meanwhile is left for the next sync.
     */
    client_rc = dev->ld_last_client_rc;
    dev->ld_last_client_rc = 0;

    /* Do not sync on error as we don't know what happened on the tape. */
    if (client_rc == 0) {
        /* the tags xattr is flushed by the sync below */
        medium_sync_tags(dev);
        rc = medium_sync(dev);

        if (!rc) {
            /* Increments statistics */
            pho_stat_incr(dev->stats.total_tosync_size,
                          sync_params->tosync_size);
            pho_stat_incr(dev->stats.total_tosync_extents,
                          sync_params->tosync_nb_extents);
        }
    } else {
        rc = client_rc;
    }

    rc2 = lrs_dev_media_update(dev, sync_params->tosync_size, rc,
                               sync_params->tosync_nb_extents,
                               sync_params->groupings_to_update);

    flush_and_reset_tosync(dev, rc);

    MUTEX_UNLOCK(&dev->ld_mutex);

    if (!rc) {
        increase_device_health(dev);
        increase_medium_health(dev->ld_dss_media_info);
    } else if (!is_medium_global_error(rc)) {
        /* take the device mutex when health reaches 0, need to be called
         * outside lock region.
         * Do not decrease health for medium global errors (ENOSPC, EROFS,
         * EDQUOT): they indicate the medium is full or read-only, not
         * defective.
         */
        decrease_device_health(dev);
        decrease_medium_health(dev, dev->ld_dss_media_info);
    }
    if (rc2) {
        rc = rc ? : rc2;
        pho_error(rc2,
                  "Failed to update media information of (family '%s', name "
                  "'%s', library '%s')",
                  rsc_family2str(dev->ld_dss_media_info->rsc.id.family),
                  dev->ld_dss_media_info->rsc.id.name,
                  dev->ld_dss_media_info->rsc.id.library);
    }

    return dev_is_failed(dev) ? rc : 0;
}

int dev_umount(struct lrs_dev *dev)
{
    struct fs_adapter_module *fsa;
    struct dss_handle *dss;
    struct pho_log log;
    int rc2;
    int rc;

    ENTRY;

    pho_stat_incr(dev->stats.nb_umount, 1);

    dss = &dev->ld_device_thread.dss;
    init_pho_log(&log, &dev->ld_dss_dev_info->rsc.id,
                 &dev->ld_dss_media_info->rsc.id, PHO_LTFS_UMOUNT);

    pho_info("umount: medium (family '%s', name '%s', library '%s') in device "
             "'%s' mounted at '%s'",
             rsc_family2str(dev->ld_dss_media_info->rsc.id.family),
             dev->ld_dss_media_info->rsc.id.name,
             dev->ld_dss_media_info->rsc.id.library,
             dev->ld_dev_path,
             dev->ld_mnt_path);
    rc = get_fs_adapter(dev->ld_dss_media_info->fs.type, &fsa);
    if (rc)
        LOG_RETURN(rc,
                   "Unable to get fs adapter '%s' to unmount medium (family "
                   "'%s', name '%s', library '%s') from device '%s'",
                   fs_type2str(dev->ld_dss_media_info->fs.type),
                   rsc_family2str(dev->ld_dss_media_info->rsc.id.family),
                   dev->ld_dss_media_info->rsc.id.name,
                   dev->ld_dss_media_info->rsc.id.library, dev->ld_dev_path);

    MUTEX_LOCK(&dev->ld_mutex);

    /*
     * Last moment the medium filesystem is accessible: persist the tags
     * on the label file xattrs, if it is still mounted (it may have been
     * unmounted under our feet, e.g. by hand). The unmount itself
     * flushes them to the medium.
     */
    if (ldm_fs_mounted(fsa, dev->ld_dev_path, dev->ld_mnt_path,
                       sizeof(dev->ld_mnt_path)) == 0)
        medium_sync_tags(dev);

    /* The pending sync requests are acknowledged by the unmount itself: as
     * no other sync will run on the medium once unmounted, its state is
     * updated in the DSS now, like a sync would do.
     */
    if (dev->ld_sync_params.tosync_array->len > 0) {
        rc2 = lrs_dev_media_update(dev, dev->ld_sync_params.tosync_size, 0,
                                   dev->ld_sync_params.tosync_nb_extents,
                                   dev->ld_sync_params.groupings_to_update);
        if (rc2)
            pho_error(rc2,
                      "Failed to update the state in the DSS of the medium "
                      "(family '%s', name '%s', library '%s') before "
                      "unmounting it",
                      rsc_family2str(dev->ld_dss_media_info->rsc.id.family),
                      dev->ld_dss_media_info->rsc.id.name,
                      dev->ld_dss_media_info->rsc.id.library);
    }
    MUTEX_UNLOCK(&dev->ld_mutex);

    rc = ldm_fs_umount(fsa, dev->ld_dev_path, dev->ld_mnt_path, &log.message);
    emit_log_after_action(dss, &log, PHO_LTFS_UMOUNT, rc);
    clean_tosync_array(dev, rc);
    if (rc) {
        pho_stat_incr(dev->stats.umount_errors, 1);
        LOG_RETURN(rc,
                   "Failed to unmount medium (family '%s', name '%s', library "
                   "'%s') mounted at '%s' on device '%s'",
                   rsc_family2str(dev->ld_dss_media_info->rsc.id.family),
                   dev->ld_dss_media_info->rsc.id.name,
                   dev->ld_dss_media_info->rsc.id.library,
                   dev->ld_mnt_path, lrs_dev_name(dev));
    }

    /* update device state and unset mount path */
    MUTEX_LOCK(&dev->ld_mutex);
    dev->ld_op_status = PHO_DEV_OP_ST_LOADED;
    dev->ld_mnt_path[0] = '\0';
    MUTEX_UNLOCK(&dev->ld_mutex);

    return 0;
}

static int dss_medium_release(struct dss_handle *dss, struct media_info *medium)
{
    int rc;

    pho_debug("unlock: medium '%s'", medium->rsc.id.name);
    rc = dss_unlock(dss, DSS_MEDIA, medium, 1, false);
    if (rc)
        LOG_RETURN(rc,
                   "Error when releasing medium (family '%s', name '%s', "
                   "library '%s') with current lock (hostname %s, owner %d)",
                   rsc_family2str(medium->rsc.id.family), medium->rsc.id.name,
                   medium->rsc.id.library, medium->lock.hostname,
                   medium->lock.owner);

    pho_lock_clean(&medium->lock);
    return 0;
}

static int dss_device_release(struct dss_handle *dss, struct dev_info *dev)
{
    int rc;

    pho_verb("unlock: device (family '%s', name '%s', library '%s')",
             rsc_family2str(dev->rsc.id.family), dev->rsc.id.name,
             dev->rsc.id.library);
    rc = dss_unlock(dss, DSS_DEVICE, dev, 1, false);
    if (rc)
        LOG_RETURN(rc,
                   "Error when releasing device (family '%s', name '%s', "
                   "library '%s') with current lock (hostname %s, owner %d)",
                   rsc_family2str(dev->rsc.id.family), dev->rsc.id.name,
                   dev->rsc.id.library, dev->lock.hostname, dev->lock.owner);

    pho_lock_clean(&dev->lock);
    return 0;
}

int dev_unload(struct lrs_dev *dev)
{
    /* let the library select the target location */
    struct media_info *unloaded_medium = NULL;
    struct lib_handle lib_hdl;
    int rc2;
    int rc;

    ENTRY;

    pho_stat_incr(dev->stats.nb_unload, 1);

    pho_verb("unload: medium (family '%s', name '%s', library '%s') from '%s'",
             rsc_family2str(dev->ld_dss_media_info->rsc.id.family),
             dev->ld_dss_media_info->rsc.id.name,
             dev->ld_dss_media_info->rsc.id.library, dev->ld_dev_path);

    rc = wrap_lib_open(dev->ld_dss_dev_info->rsc.id.family,
                       dev->ld_dss_dev_info->rsc.id.library, &lib_hdl);
    if (rc)
        LOG_RETURN(rc,
                   "Unable to open lib to unload medium (family '%s', name "
                   "'%s', library '%s') from device '%s' for %s request",
                   rsc_family_names[dev->ld_dss_dev_info->rsc.id.family],
                   dev->ld_dss_media_info->rsc.id.name,
                   dev->ld_dss_media_info->rsc.id.library,
                   lrs_dev_name(dev),
                   dev_request_kind(dev));

    rc = ldm_lib_unload(&lib_hdl, dev->ld_dss_dev_info->rsc.id.name,
                        dev->ld_dss_media_info->rsc.id.name);
    if (rc != 0) {
        pho_stat_incr(dev->stats.unload_errors, 1);
        /* Set operational failure state on this drive. It is incomplete since
         * the error can originate from a defective tape too...
         *  - consider marking both as failed.
         *  - consider maintaining lists of errors to diagnose and decide who to
         *    exclude from the cool game.
         */
        LOG_GOTO(out_close, rc, "Media unload failed");
    }

    MUTEX_LOCK(&dev->ld_mutex);
    dev->ld_op_status = PHO_DEV_OP_ST_EMPTY;
    unloaded_medium = dev->ld_dss_media_info;

    /* The releases only decrement phys_spc_free in memory, and no sync will
     * ever run for this load of the medium: save the final value in the DSS,
     * so that the space written since the last sync is not lost with the
     * device state. Best effort: the next sync of the medium will
     * recompute the value from the filesystem anyway.
     *
     * The update is done under the device lock, before the medium is
     * detached: otherwise, a release processed in between would decrement
     * the value after it was saved, and the scheduler would see the medium
     * as not loaded with a stale DSS row, and allocate its already-used
     * space.
     */
    rc = dss_media_update(&dev->ld_device_thread.dss, unloaded_medium,
                          unloaded_medium, 1, PHYS_SPC_FREE);
    if (rc)
        pho_error(rc,
                  "Failed to save the free space of medium (family '%s', name "
                  "'%s', library '%s') in the DSS at unload",
                  rsc_family2str(unloaded_medium->rsc.id.family),
                  unloaded_medium->rsc.id.name,
                  unloaded_medium->rsc.id.library);

    dev->ld_dss_media_info = NULL;
    MUTEX_UNLOCK(&dev->ld_mutex);

    rc = dss_medium_release(&dev->ld_device_thread.dss, unloaded_medium);
    lrs_medium_release(unloaded_medium);

out_close:
    rc2 = ldm_lib_close(&lib_hdl);

    return rc ? : rc2;
}

/**
 * If a medium is into dev, umount, unload and release its locks.
 */
static int dev_empty(struct lrs_dev *dev)
{
    int rc;

    ENTRY;

    if (dev->ld_op_status == PHO_DEV_OP_ST_EMPTY)
        return 0;

    /* Umount if needed */
    if (dev->ld_op_status == PHO_DEV_OP_ST_MOUNTED) {
        rc = dev_umount(dev);
        if (rc)
            return rc;
    }

    /* Follow up on unload if needed */
    if (dev->ld_op_status == PHO_DEV_OP_ST_LOADED)
        return dev_unload(dev);

    LOG_RETURN(-EINVAL,
               "We cannot empty device '%s' which is in '%s' op "
               "status.", dev->ld_dev_path, op_status2str(dev->ld_op_status));
}

static int dss_set_medium_to_failed(struct dss_handle *dss,
                                    struct media_info *media_info)
{
    pho_error(0,
              "setting medium (family '%s', name '%s', library '%s') to failed",
              rsc_family2str(media_info->rsc.id.family),
              media_info->rsc.id.name, media_info->rsc.id.library);
    media_info->rsc.adm_status = PHO_RSC_ADM_ST_FAILED;
    return dss_media_update(dss, media_info, media_info, 1, ADM_STATUS);
}

void fail_release_medium(struct lrs_dev *dev, struct media_info *medium)
{
    int rc;

    rc = dss_set_medium_to_failed(&dev->ld_device_thread.dss, medium);
    if (rc) {
        pho_error(rc,
                  "Warning we keep medium (family '%s', name '%s', library "
                  "'%s') locked because we can't set it to failed into DSS",
                  rsc_family2str(medium->rsc.id.family), medium->rsc.id.name,
                  medium->rsc.id.library);
        return;
    }

    rc = dss_medium_release(&dev->ld_device_thread.dss, medium);
    if (rc)
        pho_error(rc,
                  "Error when releasing medium (family '%s', name '%s', "
                  "library '%s') after setting it to status failed",
                  rsc_family2str(medium->rsc.id.family), medium->rsc.id.name,
                  medium->rsc.id.library);
    pho_lock_clean(&medium->lock);
}

int dev_load(struct lrs_dev *dev, struct media_info *medium)
{
    struct lib_handle lib_hdl;
    int rc2;
    int rc;

    ENTRY;

    pho_stat_incr(dev->stats.nb_load, 1);

    dev->ld_sub_request->failure_on_medium = false;
    pho_verb("load: medium (family '%s', name '%s', library '%s') into '%s'",
             rsc_family2str(medium->rsc.id.family), medium->rsc.id.name,
             medium->rsc.id.library, dev->ld_dev_path);

    /* get handle to the library depending on device type */
    rc = wrap_lib_open(dev->ld_dss_dev_info->rsc.id.family,
                       dev->ld_dss_dev_info->rsc.id.library,
                       &lib_hdl);
    if (rc)
        return rc;

    rc = ldm_lib_load(&lib_hdl, dev->ld_dss_dev_info->rsc.id.name,
                      medium->rsc.id.name);
    if (rc) {
        dev->ld_sub_request->failure_on_medium = true;
        LOG_GOTO(out_close, rc, "Media load failed");
    }

    medium = lrs_medium_acquire(&medium->rsc.id);
    if (!medium)
        GOTO(out_close, rc = -errno);

    /* update device status */
    MUTEX_LOCK(&dev->ld_mutex);
    dev->ld_op_status = PHO_DEV_OP_ST_LOADED;
    dev->ld_dss_media_info = medium;
    MUTEX_UNLOCK(&dev->ld_mutex);
    rc = 0;

out_close:
    rc2 = ldm_lib_close(&lib_hdl);
    if (rc2) {
        const struct pho_id *dev_id = lrs_dev_id(dev);
        pho_error(rc2,
                  "device (family '%s', name '%s', library '%s') failed to "
                  "close lib handle", rsc_family2str(dev_id->family),
                  dev_id->name, dev_id->library);
        /* display rc2 in the logs as this is the error of the close but return
         * rc if not nul.
         */
        rc = rc ? : rc2;
    }
    if (rc)
        pho_stat_incr(dev->stats.load_errors, 1);
    return rc;
}

/**
 * Create the label file of a tape at format, like the dirs, with the fs
 * label as content, so that the medium is self-descriptive. The freshly
 * formatted tape is mounted for this only purpose and is left mounted:
 * the file is flushed by the sync, and the LTFS index, which records it,
 * is flushed by the unmounts of the later operations. The medium stays
 * empty: the media update of the umount path, which is what turns an
 * empty medium into a used one, only runs on pending sync requests, and
 * a medium that has just been formatted has none.
 *
 * The mount and the sync go through the regular device operations:
 * whatever fails, the medium is left mounted, which the next format
 * unmounts before formatting.
 *
 * @return 0 on success, negative error code on failure: the format
 *         operation fails, and the medium is left formatted without
 *         label file.
 */
static int tape_format_label(struct lrs_dev *dev)
{
    struct media_info *medium = dev->ld_dss_media_info;
    char *label_path = NULL;
    size_t label_len;
    ssize_t size;
    int rc;
    int fd;

    /* create the label file, with the fs label as content */
    rc = asprintf(&label_path, "%s/" PHO_MEDIA_LABEL_FILE,
                  dev->ld_mnt_path);
    if (rc < 0) {
        rc = -ENOMEM;
        goto out_free;
    }

    fd = open(label_path, O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (fd < 0) {
        rc = -errno;
        pho_error(rc, "Could not create the label file '%s' of medium "
                      FMT_PHO_ID, label_path, PHO_ID(medium->rsc.id));
        goto out_free;
    }

    label_len = strlen(medium->rsc.id.name);
    size = write(fd, medium->rsc.id.name, label_len);
    if (size < 0) {
        rc = -errno;
        close(fd);
        pho_error(rc, "Could not write the label to '%s' of medium "
                      FMT_PHO_ID, label_path, PHO_ID(medium->rsc.id));
        goto out_free;
    }
    close(fd);
    if (size != (ssize_t)label_len) {
        rc = -EIO;
        pho_error(rc, "Could not write the whole label to '%s' of medium "
                      FMT_PHO_ID, label_path, PHO_ID(medium->rsc.id));
        goto out_free;
    }

    /* flush the label file to the medium */
    MUTEX_LOCK(&dev->ld_mutex);
    rc = medium_sync(dev);
    MUTEX_UNLOCK(&dev->ld_mutex);

out_free:
    free(label_path);
    return rc;
}

int dev_format(struct lrs_dev *dev, struct fs_adapter_module *fsa, bool unlock)
{
    struct media_info *medium = dev->ld_dss_media_info;
    struct ldm_fs_space space = {0};
    struct dss_handle *dss;
    uint64_t fields = 0;
    struct pho_log log;
    int rc;

    ENTRY;

    pho_stat_incr(dev->stats.nb_format, 1);

    dss = &dev->ld_device_thread.dss;
    init_pho_log(&log, &dev->ld_dss_dev_info->rsc.id, &medium->rsc.id,
                 PHO_LTFS_FORMAT);

    pho_verb("format: medium (family '%s', name '%s', library '%s')",
             rsc_family2str(medium->rsc.id.family), medium->rsc.id.name,
             medium->rsc.id.library);

    rc = ldm_fs_format(fsa, dev->ld_dev_path, medium->rsc.id.name, &space,
                       &log.message);
    emit_log_after_action(dss, &log, PHO_LTFS_FORMAT, rc);
    if (rc) {
        pho_stat_incr(dev->stats.format_errors, 1);
        LOG_RETURN(rc,
                   "Cannot format medium (family '%s', name '%s', library "
                   "'%s')", rsc_family2str(medium->rsc.id.family),
                   medium->rsc.id.name, medium->rsc.id.library);
    }

    /* Systematically use the media ID as filesystem label: the mount of
     * the label file creation below checks it
     */
    strncpy(medium->fs.label, medium->rsc.id.name, sizeof(medium->fs.label));
    medium->fs.label[sizeof(medium->fs.label) - 1] = '\0';
    fields |= FS_LABEL;

    rc = dev_mount(dev);
    if (rc)
        return rc;

    /* Like the dirs, that get their label file from their own format, a
     * tape is mounted once at format to create it.
     */
    if (medium->rsc.id.family == PHO_RSC_TAPE) {
        rc = tape_format_label(dev);
        if (rc) {
            pho_stat_incr(dev->stats.format_errors, 1);
            LOG_RETURN(rc,
                       "Cannot create the label file of medium " FMT_PHO_ID
                       " after formatting it",
                       PHO_ID(medium->rsc.id));
        }
    }

    MUTEX_LOCK(&dev->ld_mutex);
    medium->stats.nb_extent = 0;
    medium->stats.logc_spc_used = 0;
    medium->stats.phys_spc_used = space.spc_used;
    medium->stats.phys_spc_free = space.spc_avail;
    fields |= NB_EXTENT | LOGC_SPC_USED | PHYS_SPC_USED | PHYS_SPC_FREE;

    /* Post operation: update media information in DSS */
    medium->fs.status = PHO_FS_STATUS_EMPTY;
    fields |= FS_STATUS;

    if (unlock) {
        pho_verb("Removing admin lock on medium (family '%s', name '%s', "
                 "library '%s') after format as requested by client",
                 rsc_family2str(medium->rsc.id.family), medium->rsc.id.name,
                 medium->rsc.id.library);
        medium->rsc.adm_status = PHO_RSC_ADM_ST_UNLOCKED;
        fields |= ADM_STATUS;
    }

    MUTEX_UNLOCK(&dev->ld_mutex);
    /* The only concurrent modification (i.e. outside of the device thread) is
     * done when receiving a release. Since the medium has just been formatted,
     * no concurrent modifications can be done. So this is thread safe since we
     * have a reference on the medium.
     */
    rc = dss_media_update(&dev->ld_device_thread.dss, medium, medium, 1,
                          fields);
    if (rc)
        LOG_RETURN(rc,
                   "Successful format of medium (family '%s', name '%s', "
                   "library '%s') but failed to initialize its state in DSS",
                   rsc_family2str(medium->rsc.id.family), medium->rsc.id.name,
                   medium->rsc.id.library);

    return 0;
}

static void queue_format_response(struct tsqueue *response_queue,
                                  struct req_container *reqc)
{
    struct resp_container *respc = NULL;

    respc = xmalloc(sizeof(*respc));
    respc->socket_id = reqc->socket_id;
    respc->resp = xmalloc(sizeof(*respc->resp));

    pho_srl_response_format_alloc(respc->resp);

    /* Build the answer */
    respc->resp->req_id = reqc->req->id;
    respc->resp->format->med_id->family = reqc->req->format->med_id->family;
    respc->resp->format->med_id->name =
        xstrdup_safe(reqc->req->format->med_id->name);
    respc->resp->format->med_id->library =
        xstrdup_safe(reqc->req->format->med_id->library);

    tsqueue_push(response_queue, respc);
}

/* must be called with a reference on lrs_dev::ld_dss_media_info */
static bool medium_is_loaded(struct lrs_dev *dev, struct media_info *medium)
{
    return (dev_is_loaded(dev) || dev_is_mounted(dev)) &&
            pho_id_equal(&dev->ld_dss_media_info->rsc.id, &medium->rsc.id);
}

static int dev_handle_format(struct lrs_dev *dev)
{
    struct sub_request *subreq = dev->ld_sub_request;
    struct medium_switch_context context = {0};
    struct media_info *medium_to_format;
    struct req_container *reqc;
    bool req_requeued = false;
    bool lost_tlc = false;
    int rc;

    reqc = dev->ld_sub_request->reqc;
    medium_to_format = reqc->params.format.medium_to_format;

    if (medium_is_loaded(dev, medium_to_format)) {
        /* The medium to format is already loaded, use existing
         * dev->ld_dss_media_info. Keep the reference of the sub_request as it
         * will be released with the sub_request.
         */
        pho_info("medium (family '%s', name '%s', library '%s') to format is "
                 "already loaded into device (family '%s', name '%s', library "
                 "'%s')",
                 rsc_family2str(dev->ld_dss_media_info->rsc.id.family),
                 dev->ld_dss_media_info->rsc.id.name,
                 dev->ld_dss_media_info->rsc.id.library,
                 rsc_family2str(dev->ld_dss_dev_info->rsc.id.family),
                 dev->ld_dss_dev_info->rsc.id.name,
                 dev->ld_dss_dev_info->rsc.id.library);
        if (dev_is_mounted(dev)) {
            /* LTFS cannot reformat a mounted filesystem */
            rc = dev_umount(dev);
            if (rc)
                goto check_health;
        }
        goto format;
    }

    rc = dev_medium_switch(dev, medium_to_format, &context);

    if (rc == -ECONNREFUSED || rc == -EPIPE)
        lost_tlc = true;

check_health:
    if (rc && !lost_tlc) {
        if (context.failure_on_device)
            decrease_device_health(dev);

        if (subreq->failure_on_medium) {
            decrease_medium_health(dev, medium_to_format);
        } else if (dev_is_failed(dev)) {
            const struct pho_id *dev_id = lrs_dev_id(dev);
            int rc2;

            rc2 = dss_medium_release(&dev->ld_device_thread.dss,
                                         medium_to_format);
            if (rc2)
                pho_error(rc2,
                          "failed to release lock of medium (family '%s', name "
                          "'%s', library '%s') after a failure on device "
                          "(family '%s', name '%s', library '%s')",
                          rsc_family2str(medium_to_format->rsc.id.family),
                          medium_to_format->rsc.id.name,
                          medium_to_format->rsc.id.library,
                          rsc_family2str(dev_id->family), dev_id->name,
                          dev_id->library);
        } else {
            fail_release_medium(dev, medium_to_format);
        }
    }

    /* Don't requeued the request if we can't contact the TLC */
    if (rc && !lost_tlc && medium_to_format->health > 0) {
        /* Push format request back if the error is not caused by the medium */
        /* TODO: use sched retry queue */
        tsqueue_push(dev->sched_req_queue, reqc);
        req_requeued = true;
        goto out;
    } else if (rc) {
        goto out_response;
    }

format:
    rc = dev_format(dev, reqc->params.format.fsa, reqc->req->format->unlock);

out_response:
    if (!rc) {
        increase_medium_health(medium_to_format);
        increase_device_health(dev);
        queue_format_response(dev->ld_response_queue, reqc);
    } else {
        /* We don't want to set to failed the device and medium when we can't
         * reach the TLC as it's not a device/medium error.
         */
        if (!lost_tlc) {
            decrease_device_health(dev);
            decrease_medium_health(dev, medium_to_format);
        }
        queue_error_response(dev->ld_response_queue, rc, reqc);
    }

out:
    MUTEX_LOCK(&dev->ld_mutex);
    dev->ld_sub_request = NULL;
    format_medium_remove(dev->ld_ongoing_format, medium_to_format);
    if (!req_requeued)
        sub_request_free(subreq);
    MUTEX_UNLOCK(&dev->ld_mutex);

    return dev_is_failed(dev) ? rc : 0;
}

bool locked_cancel_rwalloc_on_error(struct sub_request *sub_request,
                                    bool *ended)
{
    struct req_container *reqc = sub_request->reqc;
    struct rwalloc_medium  *rwalloc_medium;

    *ended = false;
    if (!reqc->params.rwalloc.rc)
        return false;

    rwalloc_medium = &reqc->params.rwalloc.media[sub_request->medium_index];
    rwalloc_medium->status = SUB_REQUEST_CANCEL;
    *ended = is_rwalloc_ended(reqc);
    return true;
}

/**
 * Cancel this sub request if there is already an error
 *
 * If a previous error is detected with a not null rc in reqc, the medium of
 * this sub_request is freed and set to NULL and its status is set as
 * SUB_REQUEST_CANCEL.
 * If the request is ended, reqc is freed
 * If the request is canceled sub_request->reqc is set to NULL.
 *
 * @param[in]   sub_request     the rwalloc sub_request to check
 *
 * @return  True if there was an error and the medium is cancelled, false
 *          otherwise.
 */
static bool cancel_subrequest_on_error(struct sub_request *sub_request)
{
    pho_req_t *req = sub_request->reqc->req;
    bool canceled = false;
    bool ended = false;

    if (pho_request_is_format(req))
        return false;

    MUTEX_LOCK(&sub_request->reqc->mutex);
    canceled = locked_cancel_rwalloc_on_error(sub_request, &ended);
    MUTEX_UNLOCK(&sub_request->reqc->mutex);

    if (canceled) {
        if (ended)
            sched_req_free(sub_request->reqc);

        /* do not free reqc when sub_request_free is called */
        sub_request->reqc = NULL;
    }

    return canceled;
}

/**
 * Fill response container for sub requests
 *
 * In addition of filling the medium which is allocated, this function
 * also fill the dev which is elected. The dev piece of information is not
 * dedicated to the final response sent to the client, but it is a piece of
 * information internal to the LRS in case we need to cancel a request on a
 * device based on the response container.
 *
 * @param[in]   dev         device in charge of this sub request
 * @param[in]   sub_request rwalloc sub request
 */
static void fill_rwalloc_resp_container(struct lrs_dev *dev,
                                        struct sub_request *sub_request)
{
    struct resp_container *respc = sub_request->reqc->params.rwalloc.respc;
    pho_resp_t *resp = respc->resp;

    if (pho_request_is_read(sub_request->reqc->req)) {
        pho_resp_read_elt_t *rresp;

        rresp = resp->ralloc->media[sub_request->medium_index];
        rresp->fs_type = dev->ld_dss_media_info->fs.type;
        rresp->addr_type = dev->ld_dss_media_info->addr_type;
        rresp->root_path = xstrdup(dev->ld_mnt_path);
        rresp->med_id->name = xstrdup(dev->ld_dss_media_info->rsc.id.name);
        rresp->med_id->library =
            xstrdup(dev->ld_dss_media_info->rsc.id.library);
        rresp->med_id->family = dev->ld_dss_media_info->rsc.id.family;
    } else {
        pho_resp_write_elt_t *wresp;

        wresp = resp->walloc->media[sub_request->medium_index];

        /* phys_spc_free is also updated by the communication thread on release.
         * But since we are about to send an allocation response to the client,
         * we know that no concurrent release can occur. No need to lock.
         *
         * /!\ when families other than tape are allowed multiple concurrent
         * requests, the device mutex must be taken here.
         */
        wresp->avail_size = dev->ld_dss_media_info->stats.phys_spc_free;

        wresp->med_id->family = dev->ld_dss_media_info->rsc.id.family;
        wresp->root_path = xstrdup(dev->ld_mnt_path);
        wresp->med_id->name = xstrdup(dev->ld_dss_media_info->rsc.id.name);
        wresp->med_id->library =
            xstrdup(dev->ld_dss_media_info->rsc.id.library);
        wresp->fs_type = dev->ld_dss_media_info->fs.type;
        wresp->addr_type = dev->ld_dss_media_info->addr_type;
    }
}

static bool rwalloc_can_be_requeued(struct sub_request *sub_request)
{
    struct req_container *reqc = sub_request->reqc;
    struct read_media_list *list;
    pho_req_read_t *ralloc;
    size_t health;

    if (pho_request_is_write(reqc->req))
        return true;

    health = (*reqc_get_medium_to_alloc(sub_request->reqc,
                                        sub_request->medium_index))->health;
    if (!sub_request->failure_on_medium)
        return true;
    else if (health > 0)
        /* at least current medium can be retried */
        return true;

    ralloc = reqc->req->ralloc;
    list = &reqc->params.rwalloc.media_list;

    /* if possible: prepare a new candidate medium and requeue. */
    return rml_nb_usable_media(list) > ralloc->n_required;
}

/**
 * Set sub_request result in request. Called with lock on \p dev.
 *
 * If request is ended, a response is queued and the request is freed and set
 * to NULL.
 *
 * If rc is not NULL, request is requeued as an error in sched unless we face an
 * error on a medium for a read alloc request with no more available medium.
 *
 * Unless the request is requeued on error with no error on the medium, the
 * medium of this sub_request is freed and set to NULL in the request.
 *
 * @param[in]   dev                     device
 * @param[in]   sub_request             rwalloc sub_request in which we set the
 *                                      result
 * @param[in]   sub_request_rc          return code (0 means "done" with no
 *                                      error, different from 0 means we faced
 *                                      an error)
 * @param[out]  sub_request_requeued    set to true if sub_request is requeued
 *                                      in the scheduler
 * @param[out]  canceled                Set to true if the sub_request is
 *                                      canceled when filling results
 *
 * @return  a negative error code on failure
 */
static void handle_rwalloc_sub_request_result(struct lrs_dev *dev,
                                              struct sub_request *sub_request,
                                              int sub_request_rc,
                                              bool *sub_request_requeued,
                                              bool *canceled)
{
    struct req_container *reqc = sub_request->reqc;
    struct rwalloc_medium *rwalloc_medium;
    bool ended = false;

    *sub_request_requeued = false;
    *canceled = false;
    MUTEX_LOCK(&reqc->mutex);
    rwalloc_medium = &reqc->params.rwalloc.media[sub_request->medium_index];

    *canceled = locked_cancel_rwalloc_on_error(sub_request, &ended);
    if (*canceled)
        goto out_free;

    if (!sub_request_rc) {
        rwalloc_medium->status = SUB_REQUEST_DONE;
        fill_rwalloc_resp_container(dev, sub_request);

        goto try_send_response;
    }

    /* sub_request_rc is not null */
    if (sub_request_rc != -ECONNREFUSED && sub_request_rc != -EPIPE &&
        rwalloc_can_be_requeued(sub_request)) {
        /* requeue failed request in the scheduler */
        *sub_request_requeued = true;

        pho_debug("Requeuing %p (%s) on error (health %lu)", sub_request->reqc,
                  pho_srl_request_kind_str(sub_request->reqc->req),
                  rwalloc_medium->alloc_medium->health);
        tsqueue_push(dev->sched_retry_queue, sub_request);
        goto out_free;
    } else {
        /* First fatal error on rwalloc */
        reqc->params.rwalloc.rc = sub_request_rc;
        rwalloc_medium->status = SUB_REQUEST_ERROR;
        queue_error_response(dev->ld_response_queue, sub_request_rc,
                             sub_request->reqc);
        rwalloc_cancel_DONE_devices(reqc);
    }

try_send_response:
    ended = is_rwalloc_ended(reqc);
    if (!sub_request_rc && ended) {
        tsqueue_push(dev->ld_response_queue, reqc->params.rwalloc.respc);
        /* do not free the response in sched_req_free */
        reqc->params.rwalloc.respc = NULL;
    }

out_free:
    MUTEX_UNLOCK(&reqc->mutex);
    if (ended) {
        /* free the req_container and all the allocated media when we have
         * managed all the sub requests.
         */
        sched_req_free(reqc);
        /* do not free reqc again when sub_request_free is called to free
         * the other sub-requests
         */
        sub_request->reqc = NULL;
    }
}

char *mount_point(const char *id)
{
    const char *mnt_cfg;
    char *mnt_out;

    mnt_cfg = PHO_CFG_GET(cfg_lrs, PHO_CFG_LRS, mount_prefix);
    if (mnt_cfg == NULL)
        return NULL;

    /* mount the device as PHO_MNT_PREFIX<id> */
    if (asprintf(&mnt_out, "%s%s", mnt_cfg, id) < 0)
        return NULL;

    return mnt_out;
}

int dev_mount(struct lrs_dev *dev)
{
    struct dss_handle *dss = &dev->ld_device_thread.dss;
    struct fs_adapter_module *fsa;
    struct pho_log log;
    char *mnt_root;
    const char *id;
    int rc;

    pho_stat_incr(dev->stats.nb_mount, 1);

    init_pho_log(&log, &dev->ld_dss_dev_info->rsc.id,
                 &dev->ld_dss_media_info->rsc.id, PHO_LTFS_MOUNT);

    rc = get_fs_adapter(dev->ld_dss_media_info->fs.type, &fsa);
    if (rc)
        LOG_RETURN(rc, "Unable to get fs adapter to mount a medium");

    rc = ldm_fs_mounted(fsa, dev->ld_dev_path, dev->ld_mnt_path,
                        sizeof(dev->ld_mnt_path));
    if (rc == 0) {
        MUTEX_LOCK(&dev->ld_mutex);
        dev->ld_op_status = PHO_DEV_OP_ST_MOUNTED;
        MUTEX_UNLOCK(&dev->ld_mutex);
        return 0;
    }

    /**
     * @TODO If library indicates a medium is in the drive but the drive
     * doesn't, we need to query the drive to load the tape.
     */

    id = basename(dev->ld_dev_path);
    if (id == NULL)
        LOG_RETURN(-EINVAL, "Unable to get dev path basename");

    /* mount the device as PHO_MNT_PREFIX<id> */
    mnt_root = mount_point(id);
    if (!mnt_root)
        LOG_RETURN(-ENOMEM, "Unable to get mount point of %s", id);

    pho_info("mount: medium (family '%s', name '%s', library '%s') in device "
             "'%s' (family '%s', name '%s', library '%s') as '%s'",
             rsc_family2str(dev->ld_dss_media_info->rsc.id.family),
             dev->ld_dss_media_info->rsc.id.name,
             dev->ld_dss_media_info->rsc.id.library,
             dev->ld_dev_path,
             rsc_family2str(dev->ld_dss_dev_info->rsc.id.family),
             dev->ld_dss_dev_info->rsc.id.name,
             dev->ld_dss_dev_info->rsc.id.library,
             mnt_root);

    rc = ldm_fs_mount(fsa, dev->ld_dev_path, mnt_root,
                      dev->ld_dss_media_info->fs.label,
                      &log.message);
    emit_log_after_action(dss, &log, PHO_LTFS_MOUNT, rc);
    if (rc)
        goto out_free;

    /* update device state and set mount point */
    MUTEX_LOCK(&dev->ld_mutex);
    dev->ld_op_status = PHO_DEV_OP_ST_MOUNTED;
    strncpy(dev->ld_mnt_path, mnt_root, sizeof(dev->ld_mnt_path));
    dev->ld_mnt_path[sizeof(dev->ld_mnt_path) - 1] = '\0';
    MUTEX_UNLOCK(&dev->ld_mutex);

out_free:
    free(mnt_root);
    if (rc)
        pho_stat_incr(dev->stats.mount_errors, 1);
    return rc;
}

bool dev_mount_is_writable(struct lrs_dev *dev)
{
    enum fs_type fs_type = dev->ld_dss_media_info->fs.type;
    const char *fs_root = dev->ld_mnt_path;
    struct ldm_fs_space fs_info = {0};
    struct fs_adapter_module *fsa;
    struct dss_handle *dss;
    struct pho_log log;
    int rc;

    dss = &dev->ld_device_thread.dss;
    init_pho_log(&log, &dev->ld_dss_dev_info->rsc.id,
                 &dev->ld_dss_media_info->rsc.id, PHO_LTFS_DF);

    rc = get_fs_adapter(fs_type, &fsa);
    if (rc) {
        pho_error(rc, "No FS adapter found for '%s' (type %d)",
                  fs_root, fs_type);
        return false;
    }

    rc = ldm_fs_df(fsa, fs_root, &fs_info, &log.message);
    emit_log_after_action(dss, &log, PHO_LTFS_DF, rc);
    if (rc) {
        pho_error(rc, "Cannot retrieve media usage information");
        return false;
    }

    return !(fs_info.spc_flags & PHO_FS_READONLY);
}

static int dev_handle_read_write(struct lrs_dev *dev)
{
    struct sub_request *sub_request = dev->ld_sub_request;
    struct req_container *reqc = sub_request->reqc;
    struct medium_switch_context context = {0};
    struct media_info *medium_to_alloc;
    bool sub_request_requeued = false;
    char *grouping = NULL;
    bool io_ended = false;
    bool cancel = false;
    bool locked = false;
    int socket_id = 0;
    int rc = 0;

    ENTRY;

    if (cancel_subrequest_on_error(sub_request)) {
        io_ended = true;
        goto out_free;
    }

    /* saving socket_id */
    socket_id = dev->ld_sub_request->reqc->socket_id;

    /* saving grouping id */
    if (pho_request_is_write(dev->ld_sub_request->reqc->req) &&
        dev->ld_sub_request->reqc->req->walloc->grouping)
            grouping =
                xstrdup(dev->ld_sub_request->reqc->req->walloc->grouping);

    medium_to_alloc =
        reqc->params.rwalloc.media[sub_request->medium_index].alloc_medium;

    rc = dev_medium_switch_mount(dev, medium_to_alloc, &context);
    if (rc) {
        if (context.failure_on_device)
            decrease_device_health(dev);

        if (dev->ld_sub_request->failure_on_medium)
            decrease_medium_health(dev, medium_to_alloc);
        /* else: We keep the medium locked on error so that the medium stays
         * ready to be used in a new device since the medium didn't cause the
         * error.
         */

        io_ended = true;
    }

    MUTEX_LOCK(&dev->ld_mutex);
    locked = true;
    if (!rc) {
        increase_device_health(dev);
        increase_medium_health(dev->ld_dss_media_info);
    }
    handle_rwalloc_sub_request_result(dev, sub_request, rc,
                                      &sub_request_requeued,
                                      &cancel);
    if (cancel)
        io_ended = true;

out_free:
    if (!locked)
        MUTEX_LOCK(&dev->ld_mutex);

    if (!io_ended && !sub_request_requeued) {
        g_hash_table_insert(dev->ld_ongoing_io, GINT_TO_POINTER(socket_id),
                            grouping);
        pho_stat_set(dev->stats.nb_ongoing_io,
                     g_hash_table_size(dev->ld_ongoing_io) +
                     g_hash_table_size(
                         dev->ld_ongoing_partial_io_waiting_sync));
        grouping = NULL;
    }

    free(grouping);

    dev->ld_sub_request = NULL;
    if (!sub_request_requeued) {
        sub_request->reqc = NULL; /* do not free reqc in sub_request_free */
        sub_request_free(sub_request);
    }

    MUTEX_UNLOCK(&dev->ld_mutex);

    if (dev_is_failed(dev))
        return rc;

    return 0;
}

/**
 * Manage a sub request pending at device thread end.
 *
 * For a format request:
 *     if error with corresponding medium loaded,
 *         send a response error and free the format request,
 *     else
 *         request medium DSS lock and free the format request medium info,
 *         requeue the request with releasing the format.
 *
 * For a read/write sub request, fail it like a sub request error: it is
 * requeued on another device when possible, else an error response is sent
 * to the client. Such a pending sub request only exists when the medium
 * sync is parallel, as a sub request may be scheduled while the device
 * thread is synchronizing the medium.
 */
static void cancel_pending_sub_request(struct lrs_dev *device)
{
    struct sub_request *sub_request = device->ld_sub_request;
    int rc = 0;

    if (!sub_request)
        return;

    if (!pho_request_is_format(sub_request->reqc->req)) {
        bool sub_request_requeued = false;
        bool cancel = false;

        handle_rwalloc_sub_request_result(
            device, sub_request,
            device->ld_device_thread.status ?
            device->ld_device_thread.status : -ESHUTDOWN,
            &sub_request_requeued, &cancel);

        MUTEX_LOCK(&device->ld_mutex);
        device->ld_sub_request = NULL;
        if (!sub_request_requeued) {
            /* do not free reqc in sub_request_free */
            sub_request->reqc = NULL;
            sub_request_free(sub_request);
        }
        MUTEX_UNLOCK(&device->ld_mutex);

        return;
    }

    if (device->ld_device_thread.status &&
        !sub_request->reqc->params.format.medium_to_format) {
        /*
         * A NULL medium_to_format field in the format request means the medium
         * has been transfered to the device.
         */
        format_medium_remove(device->ld_ongoing_format,
                             device->ld_dss_media_info);
        queue_error_response(device->ld_response_queue,
                             device->ld_device_thread.status,
                             sub_request->reqc);

        sub_request_free(device->ld_sub_request);
    } else {
        if (sub_request->reqc->params.format.medium_to_format) {
            struct media_info *medium_to_format =
                sub_request->reqc->params.format.medium_to_format;

            format_medium_remove(device->ld_ongoing_format, medium_to_format);
            rc = dss_medium_release(&device->ld_device_thread.dss,
                                    medium_to_format);
            if (rc) {
                pho_error(rc,
                          "setting medium (family '%s', name '%s', library "
                          "'%s') to failed",
                          rsc_family2str(medium_to_format->rsc.id.family),
                          medium_to_format->rsc.id.name,
                          medium_to_format->rsc.id.library);
                medium_to_format->rsc.adm_status = PHO_RSC_ADM_ST_FAILED;
                rc = dss_media_update(&device->ld_device_thread.dss,
                                      medium_to_format, medium_to_format, 1,
                                      ADM_STATUS);
                if (rc)
                    pho_error(rc,
                              "Unable to set medium (family '%s', name '%s', "
                              "library '%s') into DSS as PHO_RSC_ADM_ST_FAILED "
                              "although we failed to release the corresponding "
                              "lock",
                              rsc_family2str(medium_to_format->rsc.id.family),
                              medium_to_format->rsc.id.name,
                              medium_to_format->rsc.id.library);
            }

            lrs_medium_release(medium_to_format);
            sub_request->reqc->params.format.medium_to_format = NULL;
        } else {
            format_medium_remove(device->ld_ongoing_format,
                                 device->ld_dss_media_info);
        }

        if (!rc) {
            /* TODO: use sched error queue */
            tsqueue_push(device->sched_req_queue, sub_request->reqc);
            free(device->ld_sub_request);
        } else {
            queue_error_response(device->ld_response_queue, rc,
                                 sub_request->reqc);

            sub_request_free(device->ld_sub_request);
        }
    }

    device->ld_sub_request = NULL;
}

/**
 * Cleanup medium when the device thread stops without error
 * - no medium: nothing to do
 * - mounted: umount and release medium
 * - loaded: simply release the medium
 *
 * We don't unload the tape when stopping the LRS.
 *
 * Finaly, we release the lock on the device.
 */
static int dev_cleanup_medium_at_stop(struct lrs_dev *device)
{
    struct media_info *stopped_medium;
    int rc;

    if (dev_is_mounted(device)) {
        const struct pho_id *med_id = lrs_dev_med_id(device);
        const struct pho_id *dev_id = lrs_dev_id(device);

        rc = dev_umount(device);
        if (rc)
            LOG_RETURN(rc,
                       "unable to unmount medium (family '%s', name '%s', "
                       "library '%s') in device (family '%s', name '%s', "
                       "library '%s') during regular exit",
                       rsc_family2str(med_id->family), med_id->name,
                       med_id->library,
                       rsc_family2str(dev_id->family), dev_id->name,
                       dev_id->library);
    }

    if (dev_is_loaded(device)) {
        const struct pho_id *med_id = lrs_dev_med_id(device);
        const struct pho_id *dev_id = lrs_dev_id(device);

        /* The releases only decrement phys_spc_free in memory, and no sync
         * will ever run for this load of the medium: the medium stays in
         * the drive when the LRS stops, so save the final value in the DSS,
         * as done at unload, or the space written since the last sync is
         * lost and reallocated after a restart. Best effort: the next sync
         * of the medium will recompute the value from the filesystem
         * anyway.
         *
         * Like at unload, the update is done under the device lock and
         * before the medium is detached, so that no release can decrement
         * the value once saved, and the scheduler cannot see the medium as
         * not loaded with a stale DSS row.
         */
        MUTEX_LOCK(&device->ld_mutex);
        stopped_medium = device->ld_dss_media_info;
        rc = dss_media_update(&device->ld_device_thread.dss, stopped_medium,
                              stopped_medium, 1, PHYS_SPC_FREE);
        if (rc)
            pho_error(rc,
                      "Failed to save the free space of medium (family '%s', "
                      "name '%s', library '%s') in the DSS during regular "
                      "exit",
                      rsc_family2str(med_id->family), med_id->name,
                      med_id->library);
        device->ld_dss_media_info = NULL;
        MUTEX_UNLOCK(&device->ld_mutex);

        rc = dss_medium_release(&device->ld_device_thread.dss,
                                stopped_medium);
        if (rc)
            LOG_RETURN(rc,
                       "unable to release DSS lock of medium (family '%s', "
                       "name '%s', library '%s') in device (family '%s', name "
                       "'%s', library '%s') during regular exit",
                       rsc_family2str(med_id->family), med_id->name,
                       med_id->library,
                       rsc_family2str(dev_id->family), dev_id->name,
                       dev_id->library);

        lrs_medium_release(stopped_medium);
    }

    rc = dss_device_release(&device->ld_device_thread.dss,
                            device->ld_dss_dev_info);
    if (rc) {
        const struct pho_id *dev_id = lrs_dev_id(device);

        LOG_RETURN(rc,
                   "Unable to release DSS lock of device (family '%s', name "
                   "'%s', library '%s') during regular exit",
                   rsc_family2str(dev_id->family), dev_id->name,
                   dev_id->library);
    }

    return 0;
}

static void fail_release_device(struct lrs_dev *dev)
{
    const struct pho_id *dev_id = lrs_dev_id(dev);
    int rc;

    dev->ld_dss_dev_info->rsc.adm_status = PHO_RSC_ADM_ST_FAILED;
    pho_error(0,
              "setting device (family '%s', name '%s', library '%s') to failed",
              rsc_family2str(dev_id->family), dev_id->name, dev_id->library);

    rc = dss_device_update(&dev->ld_device_thread.dss, dev->ld_dss_dev_info,
                           dev->ld_dss_dev_info, 1,
                           DSS_DEVICE_UPDATE_ADM_STATUS);
    if (rc) {
        const struct pho_id *dev_id = lrs_dev_id(dev);

        pho_error(rc,
                  "unable to set device (family '%s', name '%s', library '%s') "
                  "status to '%s' in DSS, we won't release the corresponding "
                  "DSS lock", rsc_family2str(dev_id->family), dev_id->name,
                  dev_id->library, rsc_adm_status2str(PHO_RSC_ADM_ST_FAILED));
        return;
    }

    rc = dss_device_release(&dev->ld_device_thread.dss,
                            dev->ld_dss_dev_info);
    if (rc) {
        const struct pho_id *dev_id = lrs_dev_id(dev);

        pho_error(rc,
                  "unable to release DSS lock of device (family '%s', name "
                  "'%s', library '%s')", rsc_family2str(dev_id->family),
                  dev_id->name, dev_id->library);
    }
}

/**
 * Cleanup the device thread on error. Since we are in an error, do not touch
 * the medium (i.e. do not unmount).
 *
 * We simply fail the medium and remove its lock if the device is loaded.
 * Then we fail the device.
 */
static void dev_cleanup_on_error(struct lrs_dev *device)
{
    struct media_info *errored_medium;
    int rc;

    if (device->ld_dss_media_info) {
        /* Save the final in-memory free space of the medium, as done at
         * unload: no sync will ever run for this load of the medium. The
         * update is done under the device lock, before the medium is
         * detached, for the same reasons as at unload. Best effort: the
         * next sync of the medium will recompute the value from the
         * filesystem anyway.
         */
        MUTEX_LOCK(&device->ld_mutex);
        errored_medium = device->ld_dss_media_info;
        rc = dss_media_update(&device->ld_device_thread.dss, errored_medium,
                              errored_medium, 1, PHYS_SPC_FREE);
        if (rc)
            pho_error(rc,
                      "Failed to save the free space of medium (family '%s', "
                      "name '%s', library '%s') in the DSS at cleanup",
                      rsc_family2str(errored_medium->rsc.id.family),
                      errored_medium->rsc.id.name,
                      errored_medium->rsc.id.library);
        device->ld_dss_media_info = NULL;
        MUTEX_UNLOCK(&device->ld_mutex);

        if (errored_medium->lock.hostname) {
            rc = dss_medium_release(&device->ld_device_thread.dss,
                                    errored_medium);
            if (rc) {
                const struct pho_id *med_id = &errored_medium->rsc.id;

                pho_error(rc,
                          "Error when releasing medium (family '%s', name "
                          "'%s', library '%s') at cleanup",
                          rsc_family2str(med_id->family), med_id->name,
                          med_id->library);
            }
        }

        lrs_medium_release(errored_medium);

        /* the medium is set to failed when the health reaches 0, no need to set
         * it to failed here.
         */
    }

    clean_tosync_array(device, device->ld_device_thread.status);

    if (dev_is_failed(device)) {
        fail_release_device(device);
    } else if (device->ld_dss_dev_info->lock.hostname) {
        /* The device thread terminated with an error before reaching a
         * terminal state (e.g. an initialization failure left it EMPTY rather
         * than FAILED). Release the DSS device lock so the device can be
         * retried without leaking a strong lock row.
         */
        rc = dss_device_release(&device->ld_device_thread.dss,
                                device->ld_dss_dev_info);
        if (rc) {
            const struct pho_id *dev_id = lrs_dev_id(device);

            pho_error(rc,
                      "unable to release DSS lock of device " FMT_PHO_ID
                      " during error cleanup", PHO_ID(*dev_id));
        }
    }
}

static void dev_thread_end(struct lrs_dev *device)
{
    ENTRY;

    /* prevent any new scheduled request to this device */
    if (thread_is_running(&device->ld_device_thread)) {
        MUTEX_LOCK(&device->ld_mutex);
        device->ld_device_thread.state = THREAD_STOPPING;
        MUTEX_UNLOCK(&device->ld_mutex);
    }

    cancel_pending_sub_request(device);

    if (!device->ld_device_thread.status) {
        int rc = dev_cleanup_medium_at_stop(device);

        if (rc) {
            const struct pho_id *dev_id = lrs_dev_id(device);

            pho_error(rc,
                      "failed to cleanup stopping device (family '%s', name "
                      "'%s', library '%s')", rsc_family2str(dev_id->family),
                      dev_id->name, dev_id->library);
            MUTEX_LOCK(&device->ld_mutex);
            device->ld_device_thread.status = rc;
            MUTEX_UNLOCK(&device->ld_mutex);
        }
    }

    if (device->ld_device_thread.status)
        dev_cleanup_on_error(device);

    g_hash_table_remove_all(device->ld_ongoing_io);
    pho_stat_set(device->stats.nb_ongoing_io, 0);
    g_hash_table_remove_all(device->ld_ongoing_partial_io_waiting_sync);
}

static int dev_perform_sync(struct lrs_dev *device, struct thread_info *thread)
{
    int rc;

    rc = dev_sync(device);
    if (rc) {
        const struct pho_id *dev_id = lrs_dev_id(device);

        LOG_RETURN(thread->status = rc,
                   "device thread (family '%s', name '%s', library "
                   "'%s'): fatal error syncing device",
                   rsc_family2str(dev_id->family), dev_id->name,
                   dev_id->library);
    }

    return 0;
}

/**
 * Main device thread loop.
 */
static void *lrs_dev_thread(void *tdata)
{
    struct lrs_dev *device = (struct lrs_dev *)tdata;
    struct thread_info *thread;

    thread = &device->ld_device_thread;

    while (!thread_is_stopped(thread)) {
        bool drain_ongoing_io;
        bool parallel_sync = dev_is_parallel_sync(device);
        int rc = 0;

        if (device->ld_sub_request &&
            cancel_subrequest_on_error(device->ld_sub_request)) {

            MUTEX_LOCK(&device->ld_mutex);
            sub_request_free(device->ld_sub_request);
            device->ld_sub_request = NULL;
            MUTEX_UNLOCK(&device->ld_mutex);
        }

        remove_canceled_sync(device);
        if (!device->ld_needs_sync)
            check_needs_sync(device->ld_handle, device);

        if (thread_is_stopping(thread) && !dev_has_ongoing_io(device) &&
            !device->ld_sub_request &&
            device->ld_sync_params.tosync_array->len == 0) {
            pho_debug("Switching to stopped");
            thread->state = THREAD_STOPPED;
        }

        /* Handle the pending sub request before running a new medium sync,
         * so that the scheduled IOs are not delayed by successive syncs when
         * the sync is parallel. On error or shutdown, the sync handler is
         * run first, as the medium state must be updated before any new IO.
         */
        if (device->ld_sub_request && !device->ld_sync_blocking &&
            (parallel_sync || !device->ld_needs_sync)) {
            pho_req_t *req = device->ld_sub_request->reqc->req;

            if (pho_request_is_format(req))
                rc = dev_handle_format(device);
            else if (pho_request_is_read(req) || pho_request_is_write(req))
                rc = dev_handle_read_write(device);
            else {
                const struct pho_id *dev_id = lrs_dev_id(device);

                pho_error(rc = -EINVAL,
                          "device thread (family '%s', name '%s', library "
                          "'%s'): invalid type (%s) in ld_sub_request",
                          rsc_family2str(dev_id->family), dev_id->name,
                          dev_id->library, pho_srl_request_kind_str(req));
            }

            if (rc) {
                const struct pho_id *dev_id = lrs_dev_id(device);

                LOG_GOTO(end_thread, thread->status = rc,
                         "device thread (family '%s', name '%s', library "
                         "'%s'): fatal error handling ld_sub_request",
                         rsc_family2str(dev_id->family), dev_id->name,
                         dev_id->library);
            }
        }

        drain_ongoing_io = !g_hash_table_size(device->ld_ongoing_io);

        /* The medium is synchronized concurrently with the ongoing IOs when
         * the sync is parallel. Otherwise, the sync waits for their end, as
         * it does on error or shutdown, to drain the device before its final
         * state update.
         */
        if (device->ld_needs_sync &&
            (drain_ongoing_io ||
             (parallel_sync && !device->ld_sync_blocking))) {
            if (dev_perform_sync(device, thread))
                goto end_thread;
        }

        /* Do not wait for a signal when a sub request is waiting to be
         * handled: it may have been pushed while the device thread was
         * synchronizing the medium, and a thread signal is lost when the
         * thread is not waiting for it.
         */
        if (!thread_is_stopped(thread) &&
            !(device->ld_sub_request && !device->ld_sync_blocking &&
              parallel_sync)) {
            rc = dev_wait_for_signal(device);
            if (rc < 0) {
                const struct pho_id *dev_id = lrs_dev_id(device);

                LOG_GOTO(end_thread, thread->status = rc,
                         "device thread (family '%s', name '%s', library "
                         "'%s'): fatal error",
                         rsc_family2str(dev_id->family), dev_id->name,
                         dev_id->library);
            }
        }
    }

end_thread:
    dev_thread_end(device);
    pthread_exit(&device->ld_device_thread.status);
}

static int dev_thread_init(struct lrs_dev *device)
{
    int rc;

    ENTRY;

    pthread_mutex_init(&device->ld_mutex, NULL);

    rc = thread_init(&device->ld_device_thread, lrs_dev_thread, device);
    if (rc)
        LOG_RETURN(rc, "Could not create device thread");

    return 0;
}

int wrap_lib_open(enum rsc_family dev_type, const char *library,
                  struct lib_handle *lib_hdl)
{
    int rc = -1;

    /* non-tape/RADOS cases: dummy lib adapter (no open required) */
    if (dev_type != PHO_RSC_TAPE && dev_type != PHO_RSC_RADOS_POOL)
        rc = get_lib_adapter(PHO_LIB_DUMMY, &lib_hdl->ld_module);

    /* tape case */
    if (dev_type == PHO_RSC_TAPE)
        rc = get_lib_adapter(PHO_LIB_SCSI, &lib_hdl->ld_module);

    /* RADOS case */
    if (dev_type == PHO_RSC_RADOS_POOL)
        rc = get_lib_adapter(PHO_LIB_RADOS, &lib_hdl->ld_module);

    if (rc)
        LOG_RETURN(rc, "Failed to get library adapter");

    return ldm_lib_open(lib_hdl, library);
}

int lrs_dev_technology(const struct lrs_dev *dev, const char **techno)
{
    const char *supported_list_csv;
    size_t nb_technologies;
    char **supported_list;
    char **device_models;
    int rc = 0;
    size_t i;

    ENTRY;

    supported_list_csv = PHO_CFG_GET(cfg_tape_model, PHO_CFG_TAPE_MODEL,
                                     supported_list);
    if (supported_list_csv == NULL)
        LOG_RETURN(-EINVAL, "Failed to read 'supported_list' in 'tape_model'");

    get_val_csv(supported_list_csv, &supported_list, &nb_technologies);

    for (i = 0; i < nb_technologies; i++) {
        const char *device_model_csv;
        char *section_name;
        size_t nb_drives;
        size_t j;

        rc = asprintf(&section_name, "drive_type \"%s_drive\"",
                      supported_list[i]);
        if (rc == -1)
            goto free_supported_list;

        rc = pho_cfg_get_val(section_name, "models", &device_model_csv);
        if (rc) {
            free(section_name);
            if (rc == -ENODATA)
                /* Not every elements of supported_list necessarily has a drive
                 * type in the config.
                 */
                continue;

            LOG_GOTO(free_supported_list, rc,
                     "failed to read 'drive_rw' in '%s'", section_name);
        }

        get_val_csv(device_model_csv, &device_models, &nb_drives);

        free(section_name);

        for (j = 0; j < nb_drives; j++) {
            if (!strcmp(device_models[j], dev->ld_dss_dev_info->rsc.model)) {
                *techno = supported_list[i];
                supported_list[i] = NULL; // do not free it later
                break;
            }
        }

        for (j = 0; j < nb_drives; j++)
            free(device_models[j]);
        free(device_models);

        if (*techno)
            break;
    }

free_supported_list:
    for (i = 0; i < nb_technologies; i++)
        free(supported_list[i]);
    free(supported_list);

    return rc;
}

/* This function is only called when we expect a loaded device.
 * Return 0 only if the device is loaded.
 */
static int check_device_state_for_load(struct lrs_dev *dev)
{
    const struct pho_id *dev_id = lrs_dev_id(dev);

    if (dev_is_failed(dev))
        LOG_RETURN(-EINVAL,
                   "cannot use failed device (family '%s', name '%s', library "
                   "'%s') to load a medium",
                   rsc_family2str(dev_id->family), dev_id->name,
                   dev_id->library);

    if (dev_is_empty(dev))
        LOG_RETURN(-EINVAL,
                   "device (family '%s', name '%s', library '%s') received a "
                   "%s sub request with no medium but the device state is %s, "
                   "abort",
                   rsc_family2str(dev_id->family), dev_id->name,
                   dev_id->library,
                   pho_srl_request_kind_str(dev->ld_sub_request->reqc->req),
                   op_status2str(dev->ld_op_status));

    return 0;
}

/**
 * Load \p medium_to_load in \p dev
 *
 * This function makes sure that we unload any tape currently in \p dev by
 * unmounting the medium first then unloading it.
 *
 * \param[in/out] dev            the device on which to load \p medium_to_load
 * \param[in]     medium_to_load the medium to load into \p dev
 *                               It can be NULL if we want to keep the same
 *                               medium in the device but still make sure that
 *                               it is in the proper state (eg. mount it if
 *                               necessary).
 * \param[in/out] context        Additional context to specify the actions to
 *                               take and whether they where successful or not.
 *
 * \return                       0 on success, negative POSIX error code on
 *                               error
 *
 */
static int dev_medium_switch(struct lrs_dev *dev,
                             struct media_info *medium_to_load,
                             struct medium_switch_context *context)
{
    const struct pho_id *dev_id;
    struct sub_request *sub_req;
    struct req_container *reqc;
    int rc;

    sub_req = dev->ld_sub_request;
    reqc = sub_req->reqc;

    if (medium_is_loaded(dev, medium_to_load)) {
        dev_id = lrs_dev_id(dev);
        /* medium already loaded in device */
        pho_debug("medium_to_alloc for device (family '%s', name '%s', library "
                  "'%s') is already loaded",
                  rsc_family2str(dev_id->family), dev_id->name,
                  dev_id->library);
        rc = check_device_state_for_load(dev);
        if (rc) {
            sub_req->failure_on_medium = true;
            return rc;
        }

        return 0;
    }

    rc = dev_empty(dev);
    if (rc) {
        dev_id = lrs_dev_id(dev);
        /* Don't set device and medium to failed, if we can't contact the TLC or
         * we lost contact with the TLC during the operation.
         */
        if (rc != -ECONNREFUSED && rc != -EPIPE) {
            context->failure_on_device = true;
            dev->ld_sub_request->failure_on_medium = true;
        }
        LOG_RETURN(rc,
                   "failed to empty device (family '%s', name '%s', library "
                   "'%s') to load medium (family '%s', name '%s', library "
                   "'%s') for %s request",
                   rsc_family2str(dev_id->family), dev_id->name,
                   dev_id->library,
                   rsc_family2str(medium_to_load->rsc.id.family),
                   medium_to_load->rsc.id.name, medium_to_load->rsc.id.library,
                   pho_srl_request_kind_str(reqc->req));
    }

    dev_id = lrs_dev_id(dev);
    pho_debug("Will load medium (family '%s', name '%s', library '%s') in "
              "device (family '%s', name '%s', library '%s')",
              rsc_family2str(medium_to_load->rsc.id.family),
              medium_to_load->rsc.id.name, medium_to_load->rsc.id.library,
              rsc_family2str(dev_id->family), dev_id->name,
              dev_id->library);
    rc = dev_load(dev, medium_to_load);
    if (rc) {
        dev_id = lrs_dev_id(dev);
        // FIXME what to do about this?
        /* Don't set the device to failed, if we can't contact the TLC or we
         * lost contact with the TLC during the operation.
         */
        if (rc != -ECONNREFUSED && rc != -EPIPE)
            context->failure_on_device = true;
        LOG_RETURN(rc,
                   "failed to load medium (family '%s', name '%s', library "
                   "'%s') in device (family '%s', name '%s', library '%s') for "
                   "%s request",
                   rsc_family2str(medium_to_load->rsc.id.family),
                   medium_to_load->rsc.id.name, medium_to_load->rsc.id.library,
                   rsc_family2str(dev_id->family), dev_id->name,
                   dev_id->library, pho_srl_request_kind_str(reqc->req));
    }

    return 0;
}

/**
 * Load and mount \p medium_to_mount in \p dev
 *
 * This fonction work in a similar way to dev_medium_switch but ensure that the
 * medium is mounted after the load.
 */
static int dev_medium_switch_mount(struct lrs_dev *dev,
                                   struct media_info *medium_to_mount,
                                   struct medium_switch_context *context)
{
    const struct pho_id *med_id;
    struct sub_request *subreq;
    struct req_container *reqc;
    int rc;

    subreq = dev->ld_sub_request;
    reqc = subreq->reqc;

    rc = dev_medium_switch(dev, medium_to_mount, context);
    if (rc)
        return rc;

    if (dev_is_mounted(dev))
        return 0;

    rc = dev_mount(dev);
    if (rc) {
        const struct pho_id *dev_id = lrs_dev_id(dev);

        context->failure_on_device = true;
        subreq->failure_on_medium = true;
        med_id = lrs_dev_med_id(dev);
        LOG_RETURN(rc,
                   "failed to mount medium (family '%s', name '%s', library "
                   "'%s') in device (family '%s', name '%s', library '%s') "
                   "for %s request. Will try another medium if possible",
                   rsc_family2str(med_id->family), med_id->name,
                   med_id->library,
                   rsc_family2str(dev_id->family), dev_id->name,
                   dev_id->library, pho_srl_request_kind_str(reqc->req));
    }

    /* LTFS can cunningly mount almost-full tapes as read-only, and so would
     * damaged disks. Mark the media as full, let it be mounted and try to find
     * a new one.
     */
    if (pho_request_is_write(reqc->req) && !dev_mount_is_writable(dev)) {
        int rc2;

        med_id = lrs_dev_med_id(dev);
        pho_warn("Media (family '%s', name '%s', library '%s') OK but mounted "
                 "R/O for %s request, marking full and retrying...",
                 rsc_family2str(med_id->family), med_id->name,
                 med_id->library, pho_srl_request_kind_str(reqc->req));
        subreq->failure_on_medium = true;
        rc = -ENOSPC;

        MUTEX_LOCK(&dev->ld_mutex);
        dev->ld_dss_media_info->fs.status = PHO_FS_STATUS_FULL;
        MUTEX_UNLOCK(&dev->ld_mutex);
        rc2 = dss_media_update(&dev->ld_device_thread.dss,
                               dev->ld_dss_media_info, dev->ld_dss_media_info,
                               1, FS_STATUS);
        if (rc2) {
            rc = rc2;
            context->failure_on_device = true;
            med_id = lrs_dev_med_id(dev);
            LOG_RETURN(rc,
                       "Unable to update DSS media (family '%s', name '%s', "
                       "library '%s') status to FULL",
                       rsc_family2str(med_id->family), med_id->name,
                       med_id->library);
        }
    }

    return 0;
}

void atomic_dev_medium_swap(struct lrs_dev *device, struct media_info *medium)
{
    struct media_info *new;
    struct media_info *old;

    MUTEX_LOCK(&device->ld_mutex);

    /* take a new reference for the device thread */
    new = lrs_medium_acquire(&medium->rsc.id);
    old = atomic_exchange(&device->ld_dss_media_info, new);

    MUTEX_UNLOCK(&device->ld_mutex);

    /* release the old reference of the device thread */
    lrs_medium_release(old);
}

struct media_info *atomic_dev_medium_get(struct lrs_dev *device)
{
    struct media_info *medium;

    MUTEX_LOCK(&device->ld_mutex);
    medium = device->ld_dss_media_info;
    if (medium)
        medium = lrs_medium_acquire(&medium->rsc.id);
    MUTEX_UNLOCK(&device->ld_mutex);

    return medium;
}
