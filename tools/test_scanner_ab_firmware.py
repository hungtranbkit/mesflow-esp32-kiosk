"""Exercise comparator interception in actual firmware, no hardware/network."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from tools.test_scanner_uart_firmware import extracted, function

ROOT=Path(__file__).resolve().parents[1]
class ScannerAbFirmware(unittest.TestCase):
    def run_firmware(self, enabled, source=None, negative=False):
        source=source or (ROOT/'esp/mesflow_app.cpp').read_text()
        with tempfile.TemporaryDirectory(prefix='scanner-ab-') as directory:
            directory=Path(directory)
            start=source.index('  if (cmd == "scanner-ab" || cmd.startsWith("scanner-ab "))')
            end=source.index('  if (maintenanceMode)',start)
            command=function(source,'static void handleScannerAbCommand(const String& cmd)')
            usb='\nvoid usbAbForTest(const String& cmd) {\n'+source[start:end]+'}\n'
            (directory/'scanner_uart_functions.h').write_text(extracted(source)+command+usb)
            binary=directory/'test'
            subprocess.run(['g++','-static','-std=c++17','-Wall','-Wextra','-Werror',
                            '-DMESFLOW_ENABLE_UNVERIFIED_PERIPHERALS=1',
                            f'-DMESFLOW_SCANNER_AB_DIAGNOSTIC={enabled}','-I',str(ROOT/'esp'),'-I',str(directory),
                            str(ROOT/'tests/host/test_scanner_ab_firmware.cpp'),'-o',str(binary)],check=True)
            command=[str(binary)]
            if os.environ.get('MESFLOW_HOST_TEST_CONTAINER')=='1':
                command=['docker','run','--rm','--network','none','--memory','64m','--read-only',
                         '--mount',f'type=bind,src={binary},dst=/test,readonly','alpine:3.22','/test']
            result=subprocess.run(command,capture_output=True)
            self.assertEqual(result.returncode,77 if negative else 0,(result.stdout+result.stderr).decode())
            if negative:self.assertIn(b'BEHAVIOR ASSERTION:',result.stderr)

    def test_actual_reader_capture_and_off_path(self):
        for enabled in (0,1):
            with self.subTest(diagnostic_build=enabled):self.run_firmware(enabled)

    def test_service_precedes_mode_early_returns(self):
        source=(ROOT/'esp/mesflow_app.cpp').read_text()
        loop=function(source,'void loop() {')
        self.assertLess(loop.index('serviceScannerAbCapture();'),loop.index('if (keypadTestActive)'))
        self.assertLess(loop.index('serviceScannerAbCapture();'),loop.index('if (setupPortalActive)'))
        console=function(source,'static bool handleConsoleCommand(String line) {')
        self.assertNotIn('handleScannerAbCommand',console)

    def test_capture_mutation_negatives(self):
        source=(ROOT/'esp/mesflow_app.cpp').read_text()
        mutations=[
            ('if (serviceScannerAbCapture()) return;','if (false && serviceScannerAbCapture()) return;'),
            ('return dev && scannerProbeProfileSupported() && maintenanceMode &&',
             'return (dev || true) && scannerProbeProfileSupported() && maintenanceMode &&'),
            ('return dev && scannerProbeProfileSupported() && maintenanceMode &&',
             'return dev && scannerProbeProfileSupported() && (maintenanceMode || true) &&'),
            ('scannerAbDraining=true;','scannerAbDraining=false;'),
            ('i<128 && scannerAbCapture.active()', 'i<1024 && scannerAbCapture.active()'),
        ]
        for before,after in mutations:
            with self.subTest(mutation=before):
                self.assertEqual(source.count(before),1)
                self.run_firmware(1,source.replace(before,after),True)
