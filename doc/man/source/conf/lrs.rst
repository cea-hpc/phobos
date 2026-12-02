[lrs] - Configuring the LRS (Local Resource Scheduler)
======================================================

This section explains how to configure the Local Resource Scheduler (LRS) in
Phobos. All LRS-related parameters should be listed under the **[lrs]** section.

*families*
----------

The **families** parameter defines the families that Phobos can handle. Phobos
can manage multiple resource families (dir, tape, etc).

The supported families are: **dir**, **tape** and **rados_pool**.
Managed families must be listed as a comma-separated list without spaces.

If this parameter is not specified, Phobos defaults to the following:
**families = tape,dir,rados_pool**.

Example:

.. code:: ini

    [lrs]
    families = tape,dir,rados_pool

*fifo_max_write_per_grouping*
-----------------------------

The **fifo_max_write_per_grouping** parameter defines the maximum number of
concurrent write operation per grouping per fifo scheduler.
Any strictly positive value limits concurrent writes up to this maximum number.
0 stands for no limit.
This parameter is only used by the fifo write schedulers.
fifo_max_write_per_grouping = 0
which will be used by Phobos to communicate between clients and the daemon.

If this parameter is not specified, Phobos defaults to the following:
**fifo_max_write_per_grouping = 0**.

Example:

.. code:: ini

    [lrs]
    fifo_max_write_per_grouping = 7

*grouping_on_dir*
-----------------

The parameter **grouping_on_dir** defines if we consider using a grouping to
choose a dir or not. Value should be either "true" or "false". Default is
"false". If the value is not "true" or "false", the default value "false" is
set.

If **grouping_on_dir** is set to "false", no grouping will be set on any dir.

Example:

.. code:: ini

    [lrs]
    grouping_on_dir = true

*lock_file*
-----------

The **lock_file** parameter defines the location of the Phobos daemon's lock
file. This file is used to prevent a new Phobos daemon from starting while
another instance is already running.

If this parameter is not specified, Phobos defaults to the following:
**lock_file = /run/phobosd/phobosd.lock**.

Example:

.. code:: ini

    [lrs]
    lock_file = /run/phobosd/phobosd.lock

*max_health*
------------

The **max_health** parameter defines the maximum value of the health counter of
a resource (dir, drive, rados_pool and tape). When an error occurs due to any
SCSI-related reason, the health counter is decreased, and it is increased when
an operation is successful. If the counter reaches zero, the resource is
considered as failed.

If this parameter is not specified, Phobos defaults to the following:
**max_health = 1**.

Example:

.. code:: ini

    [lrs]
    max_health = 5

*mount_prefix*
--------------

The **mount_prefix** parameter defines where to mount Phobos' filesystem when
using tapes. This parameter can also be used to add a prefix to the mount point.

If this parameter is not specified, Phobos defaults to the following:
**mount_prefix = /mnt/phobos-**.

Example:

.. code:: ini

    [lrs]
    mount_prefix = /mnt/phobos-

*policy*
--------

The **policy** parameter defines which policy the Phobos daemon will use to
determine which media to use to fulfill the requests it receives. The available
options are: **first_fit** or **best_fit**.

If this parameter is not specified, Phobos defaults to the following:
**policy = best_fit**.

Example:

.. code:: ini

    [lrs]
    policy = best_fit

The available policies
~~~~~~~~~~~~~~~~~~~~~~

* **first_fit**:
    The first_fit policy selects the first medium with enough space to
    satisfy the request.

* **best_fit**:
    The best_fit policy selects the medium with the smallest available space
    that can satisfy the request.

*server_socket*
---------------

The **server_socket** parameter defines the location and name of the socket
which will be used by Phobos to communicate between clients and the daemon.

If this parameter is not specified, Phobos defaults to the following:
**server_socket = /run/phobosd/lrs**.

Example:

.. code:: ini

    [lrs]
    server_socket = /run/phobosd/lrs

Thresholds for synchronization mechanism
----------------------------------------

Phobos has a synchronization mechanism to keep its file system up to date. At
the end of an I/O operation, the LRS receives a release request telling
it to perform a synchronization. To avoid triggering a synchronization every
time a release request is received, four thresholds have been introduced to
determine when synchronization should occur. Each family in Phobos has its own
thresholds.

*sync_nb_req*
~~~~~~~~~~~~~

The **sync_nb_req** parameter defines the number of released requests required
to trigger a synchronization. Its value must be a comma-separated list of
"key=value" pairs for each family. The specified value must be between **0** and
**2^32**.

If this parameter is not specified, Phobos defaults to the following:
**sync_nb_req = tape=5,dir=5,rados_pool=5**.

Example:

.. code:: ini

    [lrs]
    sync_nb_req = tape=5,dir=5,rados_pool=5

*sync_time_ms*
~~~~~~~~~~~~~~

The **sync_time_ms** parameter defines the maximum time (in milliseconds) a
request can remain released without being secured by a synchronization.
The threshold applies to the oldest pending release: it is reached even when
releases keep arriving, unlike the inactivity threshold **sync_idle_ms**.
Its value must be specified as a comma-separated list of "key=value" pairs.
The value for each family must be between **0** and **2^64**.

If this parameter is not specified, Phobos defaults to the following:
**sync_time_ms = tape=10000,dir=10,rados_pool=10**.

Example:

.. code:: ini

    [lrs]
    sync_time_ms = tape=10000,dir=10,rados_pool=10

*sync_idle_ms*
~~~~~~~~~~~~~~

The **sync_idle_ms** parameter defines the inactivity time (in milliseconds)
that triggers a synchronization: as soon as no release was received for that
long, the synchronization runs, without waiting for **sync_time_ms**.
Its value must be specified as a comma-separated list of "key=value" pairs.
The value for each family must be between **0** and **2^64**.

**0**, the default, disables this criterion. For the parameter to be taken
into account, its value must be lower than **sync_time_ms**: otherwise, the
oldest pending release always reaches **sync_time_ms** first, which triggers
the synchronization.

If this parameter is not specified, Phobos defaults to the following:
**sync_idle_ms = tape=0,dir=0,rados_pool=0**.

Example:

.. code:: ini

    [lrs]
    sync_idle_ms = tape=2000,dir=0,rados_pool=0

*sync_wsize_kb*
~~~~~~~~~~~~~~~

The **sync_wsize_kb** parameter defines the maximum global size written for all
released requests before executing a synchronization. Its value must be
specified as a comma-separated list of "key=value" pairs for each family. The
specified value is in KiB and must be between **0** and **2^54**.

If this parameter is not specified, Phobos defaults to the following:
**sync_wsize_kb = tape=1048576,dir=1048576,rados_pool=1048576**.

Example:

.. code:: ini

    [lrs]
    sync_wsize_kb = tape=1048576,dir=1048576,rados_pool=1048576

*locate_lock_expirancy*
-----------------------

The **locate_lock_expirancy** parameter defines how long a lock must be kept by
the LRS before eventually releasing it. This allows one to avoid releasing a
medium too early in case a locate command targeted it. Its specified value is
in ms, and must be between **0** and **2^64**.
0 means immediate expirancy, the scheduler will not retain the medium.

If this parameter is not specified, Phobos defaults to the following:
**locate_lock_expirancy = 0**.

Example:

.. code:: ini

    [lrs]
    locate_lock_expirancy = 300000

*nb_max_parallel_io*
--------------------

The **nb_max_parallel_io** parameter defines the maximum number of parallel IO
per device per family. Its value must be a comma-separated list of "key=value"
pairs for each family. The specified value must be between **0** and
**2^32**. **0** means unlimited. The default value is **1** for each family.
You are strongly advised to let the default value 1 for the tape family.

When this value is not **1**, the synchronization of a medium is parallel:
it is performed concurrently with the ongoing IOs of its device, which do
not delay it, and the device can still be selected for new IOs while a
synchronization is pending. Otherwise, a pending synchronization blocks the
device: it waits for the end of the ongoing IOs and the device cannot be
selected until it is done. In both cases, a running synchronization holds
the device: the releases and the dispatch of new IOs on it wait for its end.

If this parameter is not specified, Phobos defaults to the following:
**nb_max_parallel_io = tape=1,dir=1,rados_pool=1**.

Example:

.. code:: ini

    [lrs]
    nb_max_parallel_io = tape=1,dir=100,rados=10

*use_media_ranking*
-------------------

The **use_media_ranking** parameter defines whether the media ranking is
used to select the medium of a new write allocation. Its value must be a
comma-separated list of "key=value" pairs for each family, where the value
is either **true** or **false**.

The best fit is still selected first: the ranking only breaks ties of
free space between the candidate media, in favor of the medium with
the lowest ranking. As the best fit is selected at byte granularity,
media of different sizes are always decided by their free space alone:
make sure the media have the same size before relying on the ranking
to choose between them.

If this parameter is not specified, Phobos defaults to the following:
**use_media_ranking = tape=true,dir=false,rados_pool=false**.

Example:

.. code:: ini

    [lrs]
    use_media_ranking = tape=true,dir=false,rados_pool=false
