# Frame profile counters

The standalone core summarizes samples supplied by its caller. It does
not install a recorder or enable profiling in the game.

## Log entries

The following fields describe the output format for a block of samples.

- `frame-profile` records `frames partial failed occluded refresh_mhz cap_mhz`, `iv` (interval p50/p99/max), `ivn`, `span_us`, `over15 over2 under08` (intervals above 1.5 and 2 display periods or below 0.8), `h hn hcpu hblk p pcpu own`, each phase as p50/p99/max, `unwrap_cpu dxgi_cpu` and `blocks_left`.
- `frame-profile-gpu` records `gpu` (timestamped frames), `gpu_status`, `tail copy wake`, `cap_none cap_waited cap_late cap_reanchored`, `late`, `fg bg focus_changes monitor_rereads sync flags`, `submits_h submits_p submit_frames_h submit_max submits_main submit_us` and `waits_h wait_h_us wait_h_max_us sleeps_h sleep_h_us wait_p_us`.
- `frame-profile-physics` records `steps_frames steps_h steps_p step_age step_age_n`, `lock lock_samples lock_unreadable lock_free lock_main lock_main_p lock_main_waited lock_other lock_other_waited lock_other_main_p lock_owner1 lock_owner2` (thread, held, waited) and `worker_tid cells acq integ callbacks held_us sim_us cost_last_e6 cost_mean_e6` (-1 for unread values).
- Each census block emits `frame-census` (`frames` followed by per-frame p50/p99/max for `calls draws states consts textures streams shaders other_calls` and `Method=total/maximum per frame` for each method called by the game) and `frame-census-other` (`Method=total` for other callers). The entries split into parts (`part=`) of at most 1 800 bytes.

- Three additional entries per block describe presentation. The `frame-profile-present` line gives time by site inside `Present` and streaming presentation counters. The `frame-profile-waits` line groups presenting thread waits by site and caller module. The `frame-profile-wait-objects` line gives object kind, kernel type, site and module.
