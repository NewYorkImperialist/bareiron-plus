import serial, time, sys
s = serial.Serial()
s.port = '/dev/cu.usbserial-110'; s.baudrate = 115200
s.dtr = False; s.rts = False
s.open()
if len(sys.argv) > 1:          # pulse EN to reboot (IO0 stays high)
    s.dtr = False; s.rts = True; time.sleep(0.2); s.rts = False
f = open('serial.log', 'ab', 0)
while True:
    f.write(s.read(s.in_waiting or 1))
