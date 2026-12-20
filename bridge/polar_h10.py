"""Read heart rate + RR intervals from a Polar H10 (standard BLE Heart Rate service)
and publish to sleep/bedroom/h10/rr.  Usage: python polar_h10.py AA:BB:CC:DD:EE:FF"""
import asyncio, sys
from bleak import BleakClient
from common import connect, publish

HR_MEASUREMENT = "00002a37-0000-1000-8000-00805f9b34fb"
mq = connect()

def parse(data: bytearray):
    flags = data[0]
    i = 1
    if flags & 0x01:                 # 16-bit HR
        hr = int.from_bytes(data[i:i + 2], "little"); i += 2
    else:
        hr = data[i]; i += 1
    if flags & 0x08:                 # energy expended present
        i += 2
    rr = []
    if flags & 0x10:                 # RR intervals, units of 1/1024 s
        while i + 1 < len(data):
            rr.append(round(int.from_bytes(data[i:i + 2], "little") * 1000 / 1024)); i += 2
    return hr, rr

def on_hr(_, data):
    hr, rr = parse(data)
    publish(mq, "sleep/bedroom/h10/rr", {"hr_bpm": hr, "rr_ms": rr})

async def main(addr):
    while True:                      # reconnect forever: straps drop out at night
        try:
            async with BleakClient(addr) as c:
                await c.start_notify(HR_MEASUREMENT, on_hr)
                while c.is_connected:
                    await asyncio.sleep(5)
        except Exception as e:
            print("H10 disconnected:", e)
        await asyncio.sleep(10)

asyncio.run(main(sys.argv[1]))
