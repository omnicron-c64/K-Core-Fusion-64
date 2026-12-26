/* SPDX-License-Identifier: GPL-2.0-or-later
 * Start of CUSBBulkOnlyMassStorageDevice::Write() (see usbmass.sh). No data:
 * "store everything now" (SCSI SYNCHRONIZE CACHE). 0 = done, 1 = the stick
 * does not know this but still answers, negative = it no longer answers.
 * Writes already ask to be stored directly (FUA), but sticks may ignore that. */
	if (nCount == 0)
	{
		u8 Store[10] = {0x35};			// all blocks, answer when done
		if (Command (Store, sizeof Store, 0, 0, FALSE) >= 0)
		{
			return 0;
		}

		TSCSITestUnitReady Ready;		// also clears the error
		Ready.OperationCode = SCSI_OP_TEST_UNIT_READY;
		Ready.Reserved	    = 0;
		Ready.Control	    = SCSI_CONTROL;
		if (   Command (&Ready, sizeof Ready, 0, 0, FALSE) >= 0
		    || Command (&Ready, sizeof Ready, 0, 0, FALSE) >= 0)
		{
			return 1;
		}

		return Reset () == 0 ? 1 : -1;
	}
