/* SPDX-License-Identifier: GPL-3.0-or-later
 * The body of CDWHCIDevice::CancelDeviceTransactions() in Circle's
 * lib/usb/dwhcidevice.cpp; tools/build_machine.sh puts it there.
 *
 * Circle only drops what waits in the queue. A keyboard or mouse is polled
 * all the time, and after it was pulled out every failed poll starts the
 * next one at once: when its driver was deleted, one was often under way,
 * and its interrupt then used freed memory. So: drop what waits until
 * nothing of this device is under way either. New polls only start in that
 * interrupt, so with interrupts off that is final. */
	extern volatile unsigned usb_cancel_busy, usb_cancel_forced;	/* usbwatch.cpp */
	for (unsigned nTry = 0; ; nTry++)
	{
		EnterCritical ();
		m_TransactionQueue.FlushDevice (pUSBDevice);

		boolean bActive = FALSE;
		for (unsigned nChannel = 0; nChannel < m_nChannels; nChannel++)
		{
			CDWHCITransferStageData *pStageData = m_pStageData[nChannel];
			if (pStageData == 0 || pStageData->GetDevice () != pUSBDevice)
			{
				continue;
			}
			if (nTry == 0)
			{
				usb_cancel_busy++;
			}
			if (nTry < 1000)
			{
				bActive = TRUE;
				continue;
			}

			usb_cancel_forced++;
			/* 20 ms without an answer: stop the channel by hand. */
			DisableChannelInterrupt (nChannel);
			CDWHCIRegister Character (DWHCI_HOST_CHAN_CHARACTER (nChannel));
			Character.Read ();
			if (Character.IsSet (DWHCI_HOST_CHAN_CHARACTER_ENABLE))
			{
				Character.Or (DWHCI_HOST_CHAN_CHARACTER_DISABLE);
				Character.Write ();
				for (unsigned i = 0; i < 1000 && (Character.Read () & DWHCI_HOST_CHAN_CHARACTER_ENABLE); i++)
				{
					CTimer::SimpleusDelay (1);
				}
			}
			delete pStageData->GetURB ();
			delete pStageData;
			m_pStageData[nChannel] = 0;
			FreeChannel (nChannel);
		}
		LeaveCritical ();
		if (!bActive)
		{
			break;
		}
		CTimer::SimpleusDelay (20);
	}
