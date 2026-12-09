from time import sleep

from platformio.device.monitor.filters.base import DeviceMonitorFilterBase


class ResetOnOpen(DeviceMonitorFilterBase):
    NAME = "reset_on_open"

    def set_running_terminal(self, terminal):
        # PlatformIO attaches the same filter to both RX and TX.
        if self.get_running_terminal() is terminal:
            return
        super().set_running_terminal(terminal)
        terminal.serial.dtr = False
        sleep(0.2)
        terminal.serial.rts = False
