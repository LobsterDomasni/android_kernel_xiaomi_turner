/* Turner adaptation of MiCode hid_set_trigger. Offline comparison only. */
int ufshid_set_defragsize(struct ufscld_dev *cld)
{
	u32 size = U32_MAX;
	int ret;

	ret = ufshcd_query_attr_retry(cld->hba, UPIU_QUERY_OPCODE_WRITE_ATTR,
				      (enum attr_idn)QUERY_ATTR_IDN_HID_SIZE,
				      0, 0, &size);
	if (ret) {
		ERR_MSG("Set dHIDAvailableSize fail, ret=%d", ret);
		return -1;
	}
	return 0;
}
EXPORT_SYMBOL_GPL(ufshid_set_defragsize);
