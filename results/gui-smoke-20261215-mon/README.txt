GUI smoke of the run-monitor slice (2026-12-15), Xvfb 1600x1200, qucs-s Release
install of the altawr/run-monitor branch with ALTAWR_CORE_DIR + NLopt + PAGMO.
Driven interactively via xdotool (the run is deterministic: identical
200-evaluation LN_SBPLX trajectory in both phases).

ON phase (monitoring enabled, every K=1 evaluations, all three plot modes):
  10_run_dialog_sections.png     Run dialog: budget field, "Parallel execution"
                                 group (workers/freq-threads), "Live monitoring"
                                 group (OFF by default)
  11_algorithm_combo_all.png     the certified algorithm list of this build:
                                 NLopt LN_SBPLX/Grid/Random/Multistart/
                                 Archipelago/GN_MLSL_LDS/LD_CCSAQ/sga/sade/de1220
  12_multistart_rows.png         Multistart selection: k / local kernel / seed
                                 rows appear; archipelago/pagmo rows hidden;
                                 the live S-curve toggle disabled (no per-eval
                                 engine results on the multistart master commits)
  13_nlopt_selected.png          NLopt LN_SBPLX selected
  14_monitoring_enabled.png      "Watch the optimization live" + K=1 + best-cost
                                 + scatter + S curves all enabled
  15_live_midrun.png             mid-run: the "AltAWR live monitoring" window next
                                 to the modal progress dialog (window list in
                                 windows_midrun.txt), live cost plot (best curve +
                                 candidate scatter) and the live S curves of the
                                 current best; status "Evaluation 200 | best cost"
  16_final_results_view.png      the SAME window after completion, retitled
                                 "AltAWR optimization results" (windows_final.txt),
                                 live plots kept, final before/after panel added
  17_final_panel_full.png        the full window: live cost plot, live S curves,
                                 final before/after dB curves below

OFF phase (fresh state: project optsetup file and QSettings removed):
  20_dialog_defaults_fresh.png   defaults: monitoring OFF, K=10, S curves off
  22_run_progress_off.png        during the run: only the progress dialog, no
                                 live window (LIVE_SEEN=0 in off_phase_result.txt)
  22_off_finish_no_live_window.png  completion with no live window ever opened
  22b_finish_msg_off.png         the standard finish message
  23_off_plain_results_dialog.png the plain results dialog opens directly

Persistence evidence:
  optsetup_after_accept.json     <schematic>.altawr.optsetup.json written on the
                                 accepted ON run: format_version 1 with the
                                 additive budget/parallel/multistart/archipelago/
                                 pagmo_seed/monitoring members; the reopened
                                 dialog prefilled monitoring ON with K=1 from it
                                 (project file > QSettings > defaults precedence).
