#ifndef _GL_RST_H
#define _GL_RST_H

#define RST_FLAG_CHIP_RESET         0
#define RST_FLAG_DO_CORE_DUMP       BIT(0)
#define RST_FLAG_PREVENT_POWER_OFF  BIT(1)
#define RST_FLAG_DO_WHOLE_RESET     BIT(2)
#define RST_FLAG_WHOLE_RESET        (RST_FLAG_DO_CORE_DUMP | RST_FLAG_PREVENT_POWER_OFF | RST_FLAG_DO_WHOLE_RESET)
#define RST_FLAG_WF_RESET           (RST_FLAG_DO_CORE_DUMP | RST_FLAG_PREVENT_POWER_OFF)

enum _ENUM_CHIP_RESET_REASON_TYPE_T {
    RST_PROCESS_ABNORMAL_INT = 1,
    RST_DRV_OWN_FAIL,
    RST_FW_ASSERT,
    RST_FW_ASSERT_DONE,
    RST_BT_TRIGGER,
    RST_OID_TIMEOUT,
    RST_CMD_TRIGGER,
    RST_REQ_CHL_FAIL,
    RST_FW_DL_FAIL,
    RST_SER_TIMEOUT,
    RST_SLP_PROT_TIMEOUT,
    RST_REG_READ_DEADFEED,
    RST_P2P_CHNL_GRANT_INVALID_TYPE,
    RST_P2P_CHNL_GRANT_INVALID_STATE,
    RST_SCAN_RECOVERY,
    RST_ACCESS_REG_FAIL,
    RST_WIFI_ON_DRV_OWN_FAIL,
    RST_CHECK_READY_BIT_TIMEOUT,
    RST_ALLOC_CMD_FAIL,
    RST_SDIO_RX_ERROR,
    RST_WHOLE_CHIP_TRIGGER,
    RST_MDDP_MD_TRIGGER_EXCEPTION,
    RST_FWK_TRIGGER,
    RST_SCN_TRIGGER,
    RST_RX_ERROR,
    RST_WDT,
    RST_SMC_CMD_FAIL,
    RST_DEV_REG_ACCESS_FAIL,
    RST_REASON_MAX
};

enum ENUM_RESET_STATUS {
    RESET_FAIL = 0,
    RESET_SUCCESS
};

#define glResetTrigger(a, f, f2, l)            do { (void)(a); (void)(f); (void)(f2); (void)(l); } while (0)
#define glResetTriggerWithCode(a, f, c, f2, l) do { (void)(a); (void)(f); (void)(c); (void)(f2); (void)(l); } while (0)
#define GL_RESET_TRIGGER(a, f)                 do { (void)(a); (void)(f); } while (0)
#define glGetRstReason(r)                      do { (void)(r); } while (0)
#define glSetRstReason(r)                      do { (void)(r); } while (0)
#define kalIsResetting()                       (FALSE)

extern uint64_t u8ResetTime;

#endif /* _GL_RST_H */
