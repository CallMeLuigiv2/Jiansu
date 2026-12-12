## Conditions

- run 1: background CPU 3.7% at start, 2.2% at end
- run 2: background CPU 4.2% at start, 8.8% at end
- run 3: background CPU 16.4% at start, 4.6% at end

## Round trip per logical processor (median of medians, us)

- from_idle: not pinned 5.8 to 18.0; LP 0 17.9 to 18.3; LPs 1-23 5.8 to 6.0
- warm: not pinned 4.0 to 4.0; LP 0 22.6 to 23.4; LPs 1-23 4.0 to 4.1
- warm_process_no_core0: not pinned 4.0 to 4.0
- cpu_pingpong (no GPU): LP 0 0.09 to 0.10; others 0.07 to 0.30

## Every token cell

| run | placement | setting | transport | mechanism | order | token us | p90/median | enqueue us | minus work | minus chain | MHz after | clean | data |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | all_cores | layer_like | copy_engine | driver_sync | 0 | 11388 | 1.05 | - | 141.4 | -18.2 | 2820 | yes | ok |
| 1 | no_core0 | layer_like | copy_engine | driver_sync | 0 | 10647 | 1.12 | - | 108.4 | -14.4 | 2805 | yes | ok |
| 2 | all_cores | layer_like | copy_engine | driver_sync | 7 | 12293 | 1.92 | - | 173.5 | 33.2 | 2805 | yes | ok |
| 2 | no_core0 | layer_like | copy_engine | driver_sync | 7 | 11726 | 1.21 | - | 137.8 | -32.0 | 2805 | yes | ok |
| 3 | all_cores | layer_like | copy_engine | driver_sync | 4 | 12350 | 2.52 | - | 173.7 | 17.4 | 1470 | no | ok |
| 3 | no_core0 | layer_like | copy_engine | driver_sync | 4 | 10874 | 1.09 | - | 109.2 | -41.8 | 2805 | yes | ok |
| 1 | all_cores | layer_like | copy_engine | host_func | 1 | 11955 | 1.04 | 411 | 164.0 | 12.1 | 2820 | yes | ok |
| 1 | no_core0 | layer_like | copy_engine | host_func | 1 | 11435 | 1.03 | 312 | 144.8 | 22.8 | 2805 | yes | ok |
| 2 | all_cores | layer_like | copy_engine | host_func | 8 | 12350 | 1.05 | 412 | 178.6 | 27.6 | 2805 | yes | ok |
| 2 | no_core0 | layer_like | copy_engine | host_func | 8 | 11903 | 1.31 | 418 | 170.7 | 30.6 | 2805 | yes | ok |
| 3 | all_cores | layer_like | copy_engine | host_func | 5 | 16683 | 2.59 | 466 | 379.1 | 212.2 | 1890 | no | ok |
| 3 | no_core0 | layer_like | copy_engine | host_func | 5 | 11482 | 1.07 | 320 | 143.5 | 14.5 | 2805 | yes | ok |
| 1 | all_cores | layer_like | copy_engine | host_func_graph | 2 | 12224 | 1.06 | 337 | 177.4 | 35.8 | 2820 | yes | ok |
| 1 | no_core0 | layer_like | copy_engine | host_func_graph | 2 | 11579 | 1.06 | 255 | 156.6 | 24.3 | 2805 | yes | ok |
| 2 | all_cores | layer_like | copy_engine | host_func_graph | 9 | 12581 | 1.07 | 256 | 204.4 | 82.1 | 2805 | yes | ok |
| 2 | no_core0 | layer_like | copy_engine | host_func_graph | 9 | 13212 | 1.46 | 376 | 203.6 | 66.0 | 2805 | yes | ok |
| 3 | all_cores | layer_like | copy_engine | host_func_graph | 6 | 13483 | 2.21 | 427 | 217.7 | 41.6 | 1590 | no | ok |
| 3 | no_core0 | layer_like | copy_engine | host_func_graph | 6 | 11345 | 1.05 | 237 | 144.7 | 20.6 | 2805 | yes | ok |
| 1 | all_cores | layer_like | copy_engine | mailbox | 3 | 12467 | 1.07 | 958 | 178.4 | 28.1 | 2820 | yes | ok |
| 1 | no_core0 | layer_like | copy_engine | mailbox | 3 | 12278 | 1.07 | 862 | 181.1 | 42.0 | 2805 | yes | ok |
| 2 | all_cores | layer_like | copy_engine | mailbox | 0 | 14349 | 1.84 | 1430 | 250.8 | 73.7 | 1560 | no | ok |
| 2 | no_core0 | layer_like | copy_engine | mailbox | 0 | 13734 | 1.06 | 1332 | 226.6 | 58.9 | 2805 | yes | ok |
| 3 | all_cores | layer_like | copy_engine | mailbox | 7 | 17051 | 2.69 | 1270 | 393.3 | 231.5 | 1410 | no | ok |
| 3 | no_core0 | layer_like | copy_engine | mailbox | 7 | 11947 | 1.07 | 856 | 169.1 | 38.1 | 2805 | yes | ok |
| 1 | all_cores | layer_like | copy_engine | mailbox_graph | 4 | 11831 | 1.04 | 776 | 160.4 | 37.2 | 2820 | yes | ok |
| 1 | no_core0 | layer_like | copy_engine | mailbox_graph | 4 | 11936 | 1.05 | 755 | 173.9 | 41.1 | 2805 | yes | ok |
| 2 | all_cores | layer_like | copy_engine | mailbox_graph | 1 | 14459 | 1.37 | 1279 | 275.2 | 94.4 | 2805 | yes | ok |
| 2 | no_core0 | layer_like | copy_engine | mailbox_graph | 1 | 13274 | 1.06 | 1052 | 227.3 | 79.1 | 2805 | yes | ok |
| 3 | all_cores | layer_like | copy_engine | mailbox_graph | 8 | 13613 | 2.11 | 1160 | 236.2 | 87.5 | 1575 | no | ok |
| 3 | no_core0 | layer_like | copy_engine | mailbox_graph | 8 | 11921 | 1.04 | 793 | 171.3 | 47.0 | 2805 | yes | ok |
| 1 | all_cores | layer_like | zero_copy | driver_sync | 5 | 9047 | 1.03 | - | 35.2 | 29.0 | 2820 | yes | ok |
| 1 | no_core0 | layer_like | zero_copy | driver_sync | 5 | 9440 | 1.04 | - | 47.1 | 40.8 | 2805 | yes | ok |
| 2 | all_cores | layer_like | zero_copy | driver_sync | 2 | 9913 | 3.91 | - | 24.4 | 18.0 | 2805 | yes | ok |
| 2 | no_core0 | layer_like | zero_copy | driver_sync | 2 | 10417 | 1.17 | - | 71.5 | 44.8 | 2805 | yes | ok |
| 3 | all_cores | layer_like | zero_copy | driver_sync | 9 | 9735 | 2.21 | - | 50.9 | 45.1 | 2805 | yes | ok |
| 3 | no_core0 | layer_like | zero_copy | driver_sync | 9 | 9072 | 1.03 | - | 36.7 | 30.3 | 2805 | yes | ok |
| 1 | all_cores | layer_like | zero_copy | host_func | 6 | 10235 | 1.69 | 241 | 93.0 | 87.0 | 2820 | yes | ok |
| 1 | no_core0 | layer_like | zero_copy | host_func | 6 | 10213 | 1.06 | 254 | 83.0 | 76.7 | 2805 | yes | ok |
| 2 | all_cores | layer_like | zero_copy | host_func | 3 | 10251 | 1.06 | 327 | 81.8 | 75.5 | 2805 | yes | ok |
| 2 | no_core0 | layer_like | zero_copy | host_func | 3 | 10793 | 1.15 | 379 | 64.9 | 41.4 | 2805 | yes | ok |
| 3 | all_cores | layer_like | zero_copy | host_func | 0 | 29484 | 3.31 | 329 | 994.1 | 987.8 | 555 | no | ok |
| 3 | no_core0 | layer_like | zero_copy | host_func | 0 | 10050 | 1.06 | 341 | 77.1 | 70.8 | 2805 | yes | ok |
| 1 | all_cores | layer_like | zero_copy | host_func_graph | 7 | 9833 | 1.37 | 190 | 59.8 | 53.6 | 2820 | yes | ok |
| 1 | no_core0 | layer_like | zero_copy | host_func_graph | 7 | 10093 | 1.03 | 180 | 68.5 | 62.3 | 2805 | yes | ok |
| 2 | all_cores | layer_like | zero_copy | host_func_graph | 4 | 10231 | 1.04 | 260 | 68.1 | 61.7 | 2805 | yes | ok |
| 2 | no_core0 | layer_like | zero_copy | host_func_graph | 4 | 10899 | 6.51 | 260 | 39.1 | 28.8 | 1575 | no | ok |
| 3 | all_cores | layer_like | zero_copy | host_func_graph | 1 | 17938 | 2.19 | 229 | 280.4 | 272.1 | 1680 | no | ok |
| 3 | no_core0 | layer_like | zero_copy | host_func_graph | 1 | 10073 | 1.55 | 196 | 79.0 | 72.8 | 2805 | yes | ok |
| 1 | all_cores | layer_like | zero_copy | mailbox | 8 | 8890 | 2.03 | 196 | 22.4 | 16.2 | 2820 | yes | ok |
| 1 | no_core0 | layer_like | zero_copy | mailbox | 8 | 8913 | 1.04 | 264 | 29.8 | 23.7 | 2805 | yes | ok |
| 2 | all_cores | layer_like | zero_copy | mailbox | 5 | 9171 | 2.79 | 287 | 31.5 | 25.0 | 2805 | yes | ok |
| 2 | no_core0 | layer_like | zero_copy | mailbox | 5 | 18509 | 5.34 | 284 | 420.8 | 439.9 | 885 | no | ok |
| 3 | all_cores | layer_like | zero_copy | mailbox | 2 | 9467 | 3.75 | 270 | 31.5 | 25.2 | 2805 | yes | ok |
| 3 | no_core0 | layer_like | zero_copy | mailbox | 2 | 8893 | 1.07 | 248 | 22.6 | 16.3 | 2805 | yes | ok |
| 1 | all_cores | layer_like | zero_copy | mailbox_graph | 9 | 8999 | 2.08 | 113 | 24.4 | 17.8 | 2820 | yes | ok |
| 1 | no_core0 | layer_like | zero_copy | mailbox_graph | 9 | 8910 | 1.03 | 111 | 22.1 | 16.0 | 2805 | yes | ok |
| 2 | all_cores | layer_like | zero_copy | mailbox_graph | 6 | 32158 | 2.20 | 148 | 1086.8 | 1080.4 | 735 | no | ok |
| 2 | no_core0 | layer_like | zero_copy | mailbox_graph | 6 | 13154 | 4.00 | 143 | 58.1 | 51.9 | 1020 | no | ok |
| 3 | all_cores | layer_like | zero_copy | mailbox_graph | 3 | 8952 | 1.71 | 118 | 21.8 | 15.5 | 2805 | yes | ok |
| 3 | no_core0 | layer_like | zero_copy | mailbox_graph | 3 | 8880 | 1.90 | 114 | 21.3 | 15.0 | 2805 | yes | ok |
| 1 | all_cores | signal_only | copy_engine | driver_sync | 0 | 2284 | 1.05 | - | 106.8 | -20.6 | 2820 | yes | ok |
| 1 | no_core0 | signal_only | copy_engine | driver_sync | 0 | 2439 | 1.14 | - | 114.2 | -28.8 | 2820 | yes | ok |
| 2 | all_cores | signal_only | copy_engine | driver_sync | 7 | 3081 | 1.13 | - | 144.7 | -19.8 | 2805 | yes | ok |
| 2 | no_core0 | signal_only | copy_engine | driver_sync | 7 | 2512 | 1.05 | - | 117.6 | -5.0 | 2805 | yes | ok |
| 3 | all_cores | signal_only | copy_engine | driver_sync | 4 | 2813 | 1.12 | - | 132.0 | -14.2 | 2805 | yes | ok |
| 3 | no_core0 | signal_only | copy_engine | driver_sync | 4 | 2674 | 1.05 | - | 125.3 | -11.9 | 2805 | yes | ok |
| 1 | all_cores | signal_only | copy_engine | host_func | 1 | 2783 | 1.06 | 259 | 130.6 | 6.2 | 2820 | yes | ok |
| 1 | no_core0 | signal_only | copy_engine | host_func | 1 | 2769 | 1.06 | 252 | 129.9 | -21.0 | 2820 | yes | ok |
| 2 | all_cores | signal_only | copy_engine | host_func | 8 | 3991 | 1.13 | 396 | 188.0 | 2.1 | 2805 | yes | ok |
| 2 | no_core0 | signal_only | copy_engine | host_func | 8 | 2926 | 1.06 | 295 | 137.3 | 22.7 | 2805 | yes | ok |
| 3 | all_cores | signal_only | copy_engine | host_func | 5 | 3393 | 1.06 | 358 | 159.6 | 14.1 | 2805 | yes | ok |
| 3 | no_core0 | signal_only | copy_engine | host_func | 5 | 3178 | 1.05 | 322 | 149.3 | 8.8 | 2805 | yes | ok |
| 1 | all_cores | signal_only | copy_engine | host_func_graph | 2 | 3060 | 1.09 | 230 | 143.8 | 19.7 | 2820 | yes | ok |
| 1 | no_core0 | signal_only | copy_engine | host_func_graph | 2 | 2760 | 1.08 | 241 | 129.6 | 7.5 | 2820 | yes | ok |
| 2 | all_cores | signal_only | copy_engine | host_func_graph | 9 | 4099 | 1.12 | 372 | 193.2 | 28.0 | 2805 | yes | ok |
| 2 | no_core0 | signal_only | copy_engine | host_func_graph | 9 | 3167 | 1.11 | 269 | 148.8 | 11.5 | 2805 | yes | ok |
| 3 | all_cores | signal_only | copy_engine | host_func_graph | 6 | 3419 | 1.08 | 295 | 160.7 | 9.1 | 2805 | yes | ok |
| 3 | no_core0 | signal_only | copy_engine | host_func_graph | 6 | 3162 | 1.07 | 255 | 148.6 | 7.4 | 2805 | yes | ok |
| 1 | all_cores | signal_only | copy_engine | mailbox | 3 | 3652 | 1.05 | 1025 | 172.0 | 46.0 | 2820 | yes | ok |
| 1 | no_core0 | signal_only | copy_engine | mailbox | 3 | 3567 | 1.07 | 988 | 168.0 | 48.4 | 2820 | yes | ok |
| 2 | all_cores | signal_only | copy_engine | mailbox | 0 | 4585 | 1.12 | 1192 | 216.1 | 73.7 | 2805 | no | ok |
| 2 | no_core0 | signal_only | copy_engine | mailbox | 0 | 3690 | 1.05 | 790 | 173.7 | 36.1 | 2805 | yes | ok |
| 3 | all_cores | signal_only | copy_engine | mailbox | 7 | 4319 | 1.09 | 1186 | 203.7 | 56.0 | 2805 | no | ok |
| 3 | no_core0 | signal_only | copy_engine | mailbox | 7 | 3970 | 1.08 | 980 | 187.1 | 46.1 | 2805 | yes | ok |
| 1 | all_cores | signal_only | copy_engine | mailbox_graph | 4 | 3348 | 1.08 | 719 | 157.5 | 36.3 | 2820 | yes | ok |
| 1 | no_core0 | signal_only | copy_engine | mailbox_graph | 4 | 3406 | 1.11 | 700 | 160.3 | 28.0 | 2820 | yes | ok |
| 2 | all_cores | signal_only | copy_engine | mailbox_graph | 1 | 4586 | 1.22 | 1149 | 216.3 | 32.1 | 2805 | yes | ok |
| 2 | no_core0 | signal_only | copy_engine | mailbox_graph | 1 | 3627 | 1.05 | 739 | 170.7 | 34.7 | 2805 | yes | ok |
| 3 | all_cores | signal_only | copy_engine | mailbox_graph | 8 | 4258 | 1.06 | 1054 | 200.6 | 51.1 | 2805 | yes | ok |
| 3 | no_core0 | signal_only | copy_engine | mailbox_graph | 8 | 3959 | 1.03 | 698 | 186.1 | 67.0 | 2805 | no | ok |
| 1 | all_cores | signal_only | zero_copy | driver_sync | 5 | 775 | 1.05 | - | 35.0 | 27.6 | 2820 | yes | ok |
| 1 | no_core0 | signal_only | zero_copy | driver_sync | 5 | 770 | 1.07 | - | 34.8 | 27.4 | 2820 | yes | ok |
| 2 | all_cores | signal_only | zero_copy | driver_sync | 2 | 948 | 1.19 | - | 43.1 | 35.5 | 2805 | yes | ok |
| 2 | no_core0 | signal_only | zero_copy | driver_sync | 2 | 703 | 1.08 | - | 31.5 | 24.6 | 2805 | yes | ok |
| 3 | all_cores | signal_only | zero_copy | driver_sync | 9 | 827 | 1.13 | - | 37.4 | 30.6 | 2805 | yes | ok |
| 3 | no_core0 | signal_only | zero_copy | driver_sync | 9 | 761 | 1.08 | - | 34.3 | 27.5 | 2805 | yes | ok |
| 1 | all_cores | signal_only | zero_copy | host_func | 6 | 1185 | 1.06 | 253 | 54.5 | 47.7 | 2820 | yes | ok |
| 1 | no_core0 | signal_only | zero_copy | host_func | 6 | 1126 | 1.06 | 251 | 51.7 | 44.8 | 2820 | yes | ok |
| 2 | all_cores | signal_only | zero_copy | host_func | 3 | 1806 | 1.79 | 359 | 84.0 | 75.9 | 2805 | yes | ok |
| 2 | no_core0 | signal_only | zero_copy | host_func | 3 | 1134 | 1.07 | 251 | 52.0 | 45.2 | 2805 | yes | ok |
| 3 | all_cores | signal_only | zero_copy | host_func | 0 | 1396 | 1.53 | 289 | 64.5 | 57.5 | 2805 | yes | ok |
| 3 | no_core0 | signal_only | zero_copy | host_func | 0 | 1257 | 1.08 | 259 | 57.9 | 50.8 | 2805 | yes | ok |
| 1 | all_cores | signal_only | zero_copy | host_func_graph | 7 | 1144 | 1.08 | 190 | 52.6 | 45.6 | 2820 | yes | ok |
| 1 | no_core0 | signal_only | zero_copy | host_func_graph | 7 | 1116 | 1.07 | 190 | 51.2 | 44.2 | 2805 | yes | ok |
| 2 | all_cores | signal_only | zero_copy | host_func_graph | 4 | 1495 | 1.11 | 222 | 69.2 | 61.8 | 2805 | yes | ok |
| 2 | no_core0 | signal_only | zero_copy | host_func_graph | 4 | 1114 | 1.08 | 187 | 51.0 | 44.6 | 2805 | yes | ok |
| 3 | all_cores | signal_only | zero_copy | host_func_graph | 1 | 1618 | 5.96 | 240 | 75.0 | 67.2 | 2805 | yes | ok |
| 3 | no_core0 | signal_only | zero_copy | host_func_graph | 1 | 1204 | 1.08 | 192 | 55.3 | 47.9 | 2805 | yes | ok |
| 1 | all_cores | signal_only | zero_copy | mailbox | 8 | 501 | 1.05 | 229 | 21.9 | 14.9 | 2820 | no | ok |
| 1 | no_core0 | signal_only | zero_copy | mailbox | 8 | 392 | 1.10 | 118 | 16.8 | 10.0 | 2805 | yes | ok |
| 2 | all_cores | signal_only | zero_copy | mailbox | 5 | 540 | 1.19 | 257 | 23.7 | 16.4 | 2805 | yes | ok |
| 2 | no_core0 | signal_only | zero_copy | mailbox | 5 | 403 | 1.05 | 120 | 17.2 | 10.4 | 2805 | yes | ok |
| 3 | all_cores | signal_only | zero_copy | mailbox | 2 | 496 | 1.41 | 212 | 21.6 | 14.5 | 2805 | yes | ok |
| 3 | no_core0 | signal_only | zero_copy | mailbox | 2 | 436 | 1.11 | 155 | 18.8 | 11.3 | 2805 | yes | ok |
| 1 | all_cores | signal_only | zero_copy | mailbox_graph | 9 | 278 | 1.03 | 94 | 11.4 | 4.2 | 2820 | yes | ok |
| 1 | no_core0 | signal_only | zero_copy | mailbox_graph | 9 | 255 | 1.03 | 47 | 10.2 | 2.9 | 2805 | yes | ok |
| 2 | all_cores | signal_only | zero_copy | mailbox_graph | 6 | 278 | 1.20 | 90 | 11.2 | 3.1 | 2805 | yes | ok |
| 2 | no_core0 | signal_only | zero_copy | mailbox_graph | 6 | 264 | 1.08 | 59 | 10.6 | 3.3 | 2805 | yes | ok |
| 3 | all_cores | signal_only | zero_copy | mailbox_graph | 3 | 265 | 1.06 | 79 | 10.7 | 3.5 | 2805 | yes | ok |
| 3 | no_core0 | signal_only | zero_copy | mailbox_graph | 3 | 264 | 1.05 | 76 | 10.6 | 3.6 | 2805 | yes | ok |

## Clean cells only: median token time across cells (range), us

| setting | transport | mechanism | clean cells | token us | minus work, us/layer | minus chain, us/layer | p90/median | enqueue us |
|---|---|---|---|---|---|---|---|---|
| signal_only | copy_engine | driver_sync | 6 | 2593 (2284-3081) | 121.5 (106.8 to 144.7) | -17.0 (-28.8 to -5.0) | 1.05-1.14 | - |
| signal_only | copy_engine | host_func | 6 | 3052 (2769-3991) | 143.3 (129.9 to 188.0) | 7.5 (-21.0 to 22.7) | 1.05-1.13 | 308 |
| signal_only | copy_engine | host_func_graph | 6 | 3164 (2760-4099) | 148.7 (129.6 to 193.2) | 10.3 (7.4 to 28.0) | 1.07-1.12 | 262 |
| signal_only | copy_engine | mailbox | 4 | 3671 (3567-3970) | 172.9 (168.0 to 187.1) | 46.0 (36.1 to 48.4) | 1.05-1.08 | 984 |
| signal_only | copy_engine | mailbox_graph | 5 | 3627 (3348-4586) | 170.7 (157.5 to 216.3) | 34.7 (28.0 to 51.1) | 1.05-1.22 | 739 |
| signal_only | zero_copy | driver_sync | 6 | 773 (703-948) | 34.9 (31.5 to 43.1) | 27.5 (24.6 to 35.5) | 1.05-1.19 | - |
| signal_only | zero_copy | host_func | 6 | 1221 (1126-1806) | 56.2 (51.7 to 84.0) | 49.2 (44.8 to 75.9) | 1.06-1.79 | 256 |
| signal_only | zero_copy | host_func_graph | 6 | 1174 (1114-1618) | 53.9 (51.0 to 75.0) | 46.7 (44.2 to 67.2) | 1.07-5.96 | 191 |
| signal_only | zero_copy | mailbox | 5 | 436 (392-540) | 18.8 (16.8 to 23.7) | 11.3 (10.0 to 16.4) | 1.05-1.41 | 155 |
| signal_only | zero_copy | mailbox_graph | 6 | 265 (255-278) | 10.6 (10.2 to 11.4) | 3.4 (2.9 to 4.2) | 1.03-1.20 | 78 |
| layer_like | copy_engine | driver_sync | 5 | 11388 (10647-12293) | 137.8 (108.4 to 173.5) | -18.2 (-41.8 to 33.2) | 1.05-1.92 | - |
| layer_like | copy_engine | host_func | 5 | 11903 (11435-12350) | 164.0 (143.5 to 178.6) | 22.8 (12.1 to 30.6) | 1.03-1.31 | 411 |
| layer_like | copy_engine | host_func_graph | 5 | 12224 (11345-13212) | 177.4 (144.7 to 204.4) | 35.8 (20.6 to 82.1) | 1.05-1.46 | 256 |
| layer_like | copy_engine | mailbox | 4 | 12372 (11947-13734) | 179.7 (169.1 to 226.6) | 40.0 (28.1 to 58.9) | 1.06-1.07 | 910 |
| layer_like | copy_engine | mailbox_graph | 5 | 11936 (11831-14459) | 173.9 (160.4 to 275.2) | 47.0 (37.2 to 94.4) | 1.04-1.37 | 793 |
| layer_like | zero_copy | driver_sync | 6 | 9588 (9047-10417) | 41.9 (24.4 to 71.5) | 35.5 (18.0 to 45.1) | 1.03-3.91 | - |
| layer_like | zero_copy | host_func | 5 | 10235 (10050-10793) | 81.8 (64.9 to 93.0) | 75.5 (41.4 to 87.0) | 1.06-1.69 | 327 |
| layer_like | zero_copy | host_func_graph | 4 | 10083 (9833-10231) | 68.3 (59.8 to 79.0) | 62.0 (53.6 to 72.8) | 1.03-1.55 | 193 |
| layer_like | zero_copy | mailbox | 5 | 8913 (8890-9467) | 29.8 (22.4 to 31.5) | 23.7 (16.2 to 25.2) | 1.04-3.75 | 264 |
| layer_like | zero_copy | mailbox_graph | 4 | 8931 (8880-8999) | 22.0 (21.3 to 24.4) | 15.7 (15.0 to 17.8) | 1.03-2.08 | 113 |

host_func callbacks ran on LPs [0, 1, 2, 3, 5, 7, 8, 9, 10, 11, 13, 15, 17, 19, 20, 21, 22, 23] (all_cores)

host_func callbacks ran on LPs [2, 3, 5, 7, 8, 9, 10, 11, 13, 15, 17, 19, 20, 21, 22, 23] (no_core0)
