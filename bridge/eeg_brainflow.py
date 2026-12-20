"""Stream EEG with BrainFlow, publish band powers every 30 s epoch,
and save raw data to a CSV for offline staging (YASA).
Ganglion (native BLE):  python eeg_brainflow.py ganglion
Muse S:                 python eeg_brainflow.py muse
The headset MUST run on its own battery. Never connect electrodes to anything mains powered."""
import sys, time, datetime, pathlib
from brainflow.board_shim import BoardShim, BrainFlowInputParams, BoardIds
from brainflow.data_filter import DataFilter
from common import connect, publish

BOARDS = {"ganglion": BoardIds.GANGLION_NATIVE_BOARD, "muse": BoardIds.MUSE_S_BOARD}
EPOCH_S = 30
board_id = BOARDS[sys.argv[1] if len(sys.argv) > 1 else "ganglion"]

params = BrainFlowInputParams()
board = BoardShim(board_id, params)
fs = BoardShim.get_sampling_rate(board_id)
eeg_ch = BoardShim.get_eeg_channels(board_id)
out = pathlib.Path("data"); out.mkdir(exist_ok=True)
raw_file = out / f"eeg_{datetime.date.today()}.csv"

mq = connect()
board.prepare_session()
board.start_stream(45000 * 10)
print(f"Streaming {sys.argv[1:]} at {fs} Hz, raw to {raw_file}")
try:
    while True:
        time.sleep(EPOCH_S)
        data = board.get_board_data()            # everything since last call
        if data.shape[1] < fs * EPOCH_S * 0.8:
            continue                             # dropped connection, skip epoch
        DataFilter.write_file(data, str(raw_file), "a")
        bands, _ = DataFilter.get_avg_band_powers(data, eeg_ch, fs, True)
        delta, theta, alpha, beta, gamma = (round(float(b), 4) for b in bands)
        publish(mq, "sleep/bedroom/eeg/bands",
                {"delta": delta, "theta": theta, "alpha": alpha, "beta": beta, "gamma": gamma})
finally:
    board.stop_stream(); board.release_session()
