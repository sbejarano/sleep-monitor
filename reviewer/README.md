# Nightly AI sleep review

Every morning the Pi pulls last night's data from InfluxDB, compares it with your recent nights and
habit tags, and asks Claude for a short review: a headline, what changed, up to 4 suggestions, and
one thing to try tonight. The result shows on the bedside screen under **Last night** (link in the
dashboard header) and is also saved as `~/sleep-monitor/reviews/<night>.md`.

Not medical advice. The MAX30102 is a hobby sensor; the review says so when it matters.

## What it reads
| Data | Source | Used for |
|---|---|---|
| CO2, room temp/RH, VOC/NOx (PM2.5 later) | air node (`env`, `pm`) | room conditions over the night |
| SpO2, heart rate | wrist node (`spo2`, zeros = no contact are skipped) | mean SpO2, dips per hour (ODI3), minutes below 90 % and 94 % |
| Sound dB, background level, snore count/minutes, noise events | mics node (`audio`) | when present |
| Light (lux), minutes above 1 lux | air node TSL2591 (`light`) | when present |
| Breathing rate, heart rate, presence, motion | radar node (`vitals`) | in-bed time, getting up, sleep stages |
| Habit tags | form at http://10.0.0.127:8080 (`tags`) | comparing nights by habit |

"In bed" is the span with valid wrist readings. The night window is 8 PM to noon (or to the time
the job runs, if earlier). Each night's numbers are cached in InfluxDB as `night_stats`, so the
review can compare up to 30 nights. On the first run it backfills the last 14 nights from raw data.

## Sleep stages (radar estimate)
Before calling Claude, the job runs `sleep_stages.py` over the night's radar data and gives every minute a stage:
**away**, **awake**, **light/REM** or **deep**. It is a fixed rule set (same data, same answer), not EEG:

- **Away**: radar presence under half the minute.
- **Awake**: before the first 10 still minutes in bed (falling asleep), movement in 2 of 3 minutes, or heart
  rate 12+ bpm above the night's sleeping median.
- **Deep**: breathing very regular over a 7-minute window (SD/mean <= 6 %), heart rate steady (SD <= 2.5 bpm) and
  in the lower half of the night's sleeping range, and no movement within 3 minutes. Stretches under 5 min count as light.
- **Light/REM**: everything else while asleep (REM can't be told apart without EEG).

Radar artifacts are filtered first (breathing outside 8-30/min, heart rate outside 40-105, single minutes far from
the 15-minute rolling median). Movement is relative to the night's typical `motion` value, so its unit doesn't matter.
If under 40 % of the in-bed minutes have breathing data, no stages are written for that night.

Results: InfluxDB `sleep_stage` (field `stage`: 0 away, 1 awake, 2 light/REM, 3 deep), new `night_stats` fields
(`deep_min`, `time_to_deep_min`, `sleep_onset_min`, `asleep_min`, `waso_min`, `awakenings`, `sleep_eff_pct`,
`deep_pct`, `stage_coverage_pct`...), the hypnogram and tiles on **Last night**, and a per-minute CSV with every
input and feature in `~/sleep-monitor/reviews/stages-<night>.csv`.

**Tuning:** edit `reviewer/stage_config.json` (it is mounted into the container, no rebuild needed), then
recompute without calling Claude and look at the hypnogram:
```bash
docker compose --profile jobs run --rm reviewer --stages-only                     # last night
docker compose --profile jobs run --rm reviewer --stages-only --night 2026-12-11  # a specific night
```
When the EEG runs, compare its stages minute by minute with the CSV and adjust the thresholds.

## Install (once, on the Pi)

1. **Get an API key.** Sign in at https://platform.claude.com, add a little credit under Billing
   (a review costs about 5 to 15 cents, so about $2 to $4 a month), then create a key under
   **API keys**.
2. **Put the key in `.env`** (never commit it):
   ```bash
   cd ~/sleep-monitor
   nano .env      # add these two lines at the end
   ANTHROPIC_API_KEY=sk-ant-...
   REVIEW_MODEL=claude-opus-5-5
   ```
   For roughly half the cost, use `REVIEW_MODEL=claude-sonnet-5-5`.
3. **Copy the updated files** to the Pi (`reviewer/`, `docker-compose.yml`, `grafana/dashboards/`),
   then build the job and reload Grafana so the new dashboard appears:
   ```bash
   docker compose --profile jobs build reviewer
   docker compose restart grafana
   ```
4. **Check the data it would send** (no API call, nothing written):
   ```bash
   docker compose --profile jobs run --rm reviewer --dry-run | less
   ```
   Look at `last_night.stats` and `data_minutes`: every sensor that ran should have minutes.
5. **Run one real review** and open the **Last night** dashboard:
   ```bash
   docker compose --profile jobs run --rm reviewer
   ```
6. **Schedule it every morning** (8:00 here; set it to a bit after you usually get up):
   ```bash
   mkdir -p ~/sleep-monitor/reviews
   crontab -e
   # add this line:
   0 8 * * * cd $HOME/sleep-monitor && /usr/bin/docker compose --profile jobs run --rm reviewer >> reviews/cron.log 2>&1
   ```
   Check it the next morning with `tail -30 ~/sleep-monitor/reviews/cron.log`.

## Useful commands
- Redo a night (e.g. after filling in the habits form late): `docker compose --profile jobs run --rm reviewer --night 2026-12-09`
  The dashboard always shows the newest run.
- Change the window: add `NIGHT_START=21:00` / `NIGHT_END=10:00` under `reviewer: environment:` in docker-compose.yml.

## Getting good suggestions
- Fill in the habits form every night, even on "normal" nights: the comparisons need both kinds.
- Change one thing at a time for a few nights (the review's "Try tonight" line is meant for that).
- After about 2 weeks the review starts to see real patterns; before that it will call them hunches.
