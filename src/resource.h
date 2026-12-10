#ifndef RESOURCE_H
#define RESOURCE_H

#define IDI_APP                  101

/* 主窗口控件 ID */
#define IDC_LABEL_SERVER         1001
#define IDC_EDIT_SERVER          1002
#define IDC_LABEL_PORT           1003
#define IDC_EDIT_PORT            1004
#define IDC_LABEL_INTERVAL       1005
#define IDC_EDIT_INTERVAL        1006
#define IDC_LABEL_RETRY          1007
#define IDC_EDIT_RETRY           1008
#define IDC_LABEL_TIMEOUT        1009
#define IDC_EDIT_TIMEOUT         1010
#define IDC_LABEL_MAXOFF         1011
#define IDC_EDIT_MAXOFF          1012
#define IDC_LABEL_MINOFF         1013
#define IDC_EDIT_MINOFF          1014
#define IDC_CHECK_FORCE          1015
#define IDC_CHECK_SYNCONSTART    1016
#define IDC_CHECK_ALLOWLARGE     1017
#define IDC_CHECK_LOGENABLED     1018
/* 1019/1020/1021 曾用于日志路径编辑框与"浏览"按钮，界面已不再展示日志路径，
   相关控件从未创建，故一并移除以免误用。 */
#define IDC_BTN_SYNC_NOW         1022
#define IDC_BTN_SAVE             1023
#define IDC_BTN_RELOAD           1024
#define IDC_BTN_VIEW_LOG         1025
#define IDC_BTN_OPEN_DIR         1026
#define IDC_BTN_EDIT_CONFIG      1027
#define IDC_BTN_ABOUT            1028
#define IDC_BTN_MINIMIZE         1029
#define IDC_BTN_EXIT             1030
#define IDC_LABEL_STATUS         1031
#define IDC_LABEL_LASTSYNC       1032
#define IDC_LABEL_OFFSET         1033
#define IDC_LABEL_RTT            1034
#define IDC_LABEL_NEXTSYNC       1035
#define IDC_LABEL_CFG_PATH       1036
#define IDC_GROUP_STATUS         1037
#define IDC_GROUP_CONFIG         1038
#define IDC_GROUP_ACTIONS        1039
#define IDC_GROUP_SERVICE        1040
#define IDC_LABEL_SVC_STATUS     1041
#define IDC_BTN_SVC_INSTALL      1042
#define IDC_BTN_SVC_UNINSTALL    1043
#define IDC_BTN_SVC_START        1044
#define IDC_BTN_SVC_STOP         1045
#define IDC_LABEL_SVC_HINT       1046
#define IDC_BTN_SET_PWD          1047
#define IDC_BTN_CLEAR_PWD        1048
#define IDC_LABEL_PWD_STATUS     1049
#define IDC_CHECK_AUTOSTART      1050

/* 本机时钟服务 (W32Time NTP Server) 的控件 ID 已移除：
   该功能只在教师端（teacher.exe / lms_teachui.c）提供，学生端界面不再有此入口。 */

/* 桌面水印 */
#define IDC_CHECK_WATERMARK      1057
#define IDC_EDIT_WM_TEXT         1058
#define IDC_LABEL_WM_TEXT        1059
#define IDC_LABEL_WM_SIZE        1060
#define IDC_EDIT_WM_SIZE         1061
#define IDC_LABEL_WM_OPACITY     1062
#define IDC_EDIT_WM_OPACITY      1063
#define IDC_CHECK_WM_ONTOP       1064

/* 标签页 */
#define IDC_TAB                  1070

/* 网络防护（禁止打开网络设置） */
#define IDC_GROUP_NETLOCK        1071
#define IDC_CHECK_NETLOCK        1072
#define IDC_CHECK_NETLOCK_UI     1073
#define IDC_CHECK_NETLOCK_HIDE   1074
#define IDC_CHECK_NETLOCK_REEN   1075
#define IDC_CHECK_NETLOCK_REST   1076
#define IDC_LABEL_NETLOCK_STATUS 1077
#define IDC_LABEL_NETLOCK_LAST   1078
#define IDC_BTN_NETLOCK_APPLY    1079
#define IDC_BTN_NETLOCK_REMOVE   1080
#define IDC_BTN_NETLOCK_REFRESH  1081
#define IDC_LABEL_NETLOCK_HINT   1082
#define IDC_LABEL_NETLOCK_STAT   1083

/* 机房管理：主窗口入口 + 教师端管理窗口 */
#define IDC_BTN_LMS               1084
#define IDC_LMS_LIST              1090
#define IDC_LMS_STAT              1091
#define IDC_LMS_BTN_ROSTER        1092
#define IDC_LMS_BTN_CFG           1093
#define IDC_LMS_BTN_TIMESRC       1094
#define IDC_LMS_BTN_LOCALCFG      1095
#define IDC_LMS_MSG_TITLE         1096
#define IDC_LMS_MSG_BODY          1097
#define IDC_LMS_MSG_ACK           1098
#define IDC_LMS_BTN_SEND_SEL      1099
#define IDC_LMS_BTN_SEND_ALL      1100
#define IDC_LMS_MSG_STAT          1101
#define IDC_LMS_CLS               1102
#define IDC_LMS_DEADLINE          1103
#define IDC_LMS_BTN_ATT_START     1104
#define IDC_LMS_BTN_ATT_STOP      1105
#define IDC_LMS_BTN_EXPORT        1106
#define IDC_LMS_ATT_STAT          1107
#define IDC_LMS_EVENT             1108
#define IDC_LMS_BTN_REFRESH       1109
#define IDC_LMS_CLS_LBL           1110
#define IDC_LMS_DEADLINE_LBL      1111
#define IDC_LMS_MIN_LBL           1112
#define IDC_LMS_MSG_TITLE_LBL     1113
#define IDC_LMS_MSG_BODY_LBL      1114
#define IDC_LMS_BTN_PASTE         1115
#define IDC_LMS_BTN_CLASS_SWITCH  1116
#define IDC_LMS_BTN_RECALL        1117

/* 教师端三页签 */
#define IDC_LMS_TAB               1200
#define IDC_LMS_PAGE_ATT          1201
#define IDC_LMS_PAGE_STU          1202
#define IDC_LMS_PAGE_SYS          1203
#define IDC_LMS_STU_LIST          1204
#define IDC_LMS_STU_FILTER        1205
#define IDC_LMS_STU_STAT          1206
#define IDC_LMS_STU_CLS_LBL       1207
#define IDC_LMS_BTN_STU_ADD       1208
#define IDC_LMS_BTN_STU_EDIT      1209
#define IDC_LMS_BTN_STU_DEL       1210
#define IDC_LMS_STU_HINT          1211
#define IDC_LMS_SYS_GROUP         1212

/* 学生编辑对话框 */
#define IDC_STU_E_CLS             1220
#define IDC_STU_E_SID             1221
#define IDC_STU_E_NAME            1222
#define IDC_STU_E_IP              1223
#define IDC_STU_E_SEAT            1224
#define IDC_STU_E_SAVE            1225
#define IDC_STU_E_CANCEL          1226

/* 批量更新页（独立页签，展示所有在线机器与下发进度） */
#define IDC_LMS_PAGE_UPD          1230
#define IDC_LMS_UPD_LIST          1231
#define IDC_LMS_UPD_PKG_LBL       1232
#define IDC_LMS_UPD_PKG_INFO      1233
#define IDC_LMS_BTN_UPD_PICK      1234
#define IDC_LMS_BTN_UPD_START     1235
#define IDC_LMS_BTN_UPD_APPLY     1236
#define IDC_LMS_UPD_STAT          1237
#define IDC_LMS_UPD_HINT          1238
#define IDC_LMS_BTN_UPD_REBOOT    1250
#define IDC_LMS_BTN_UPD_DEL       1253
/* 批量管理：执行方式（全部 / 选中），四个动作按钮共用这一处范围 */
#define IDC_LMS_UPD_SCOPE_LBL     1257
#define IDC_LMS_UPD_SCOPE_ALL     1258
#define IDC_LMS_UPD_SCOPE_SEL     1259
#define IDC_LMS_UPD_SCOPE_HINT    1260
/* 批量管理：执行脚本（模式单选 / 来源 / 参数 / 超时 / 执行按钮） */
#define IDC_LMS_SCR_MODE_TRANS    1269
#define IDC_LMS_SCR_MODE_LOCAL    1270
#define IDC_LMS_BTN_SCR_PICK      1271
#define IDC_LMS_SCR_INFO          1272
#define IDC_LMS_SCR_LOCAL_PATH    1273
#define IDC_LMS_SCR_LOCAL_SHA     1274
#define IDC_LMS_SCR_ARGS          1275
#define IDC_LMS_SCR_TIMEOUT       1276
#define IDC_LMS_BTN_SCR_EXEC      1277
#define IDC_LMS_SCR_PATH_LBL      1278
#define IDC_LMS_SCR_SHA_LBL       1279
#define IDC_LMS_SCR_ARGS_LBL      1280
#define IDC_LMS_SCR_TIMEOUT_LBL   1281
/* 消息类型：一次消息 / 常驻消息 */
#define IDC_LMS_MSG_ONCE           1254
#define IDC_LMS_MSG_PIN            1255
/* 系统设置：开通本机时钟服务（W32Time NTP Server） */
#define IDC_LMS_BTN_NTPSRV         1256

/* 签到明细 */
#define IDC_LMS_BTN_ATT_MISS      1240
#define IDC_ATT_D_TITLE           1241
#define IDC_ATT_D_MISS_LBL        1242
#define IDC_ATT_D_MISS_LIST       1243
#define IDC_ATT_D_DONE_LBL        1244
#define IDC_ATT_D_DONE_LIST       1245
#define IDC_ATT_D_COPY            1246
#define IDC_ATT_D_EXPORT          1247
#define IDC_ATT_D_CLOSE           1248

/* 导入方式选择 */
#define IDC_IMP_APPEND            1230
#define IDC_IMP_REPLACE           1231
#define IDC_IMP_CANCEL            1232

/* 富文本编辑器（教师端「消息推送」面板）
   正文用 RichEdit50W，工具条与图片条是它的配套控件。 */
#define IDC_LMS_RICH_BODY         1260   /* 正文 RichEdit */
#define IDC_LMS_RICH_BAR          1261   /* 图片条（自绘） */
#define IDC_LMS_RICH_B            1262   /* 加粗 */
#define IDC_LMS_RICH_I            1263   /* 斜体 */
#define IDC_LMS_RICH_U            1264   /* 下划线 */
#define IDC_LMS_RICH_BIG          1265   /* 字号 + */
#define IDC_LMS_RICH_SMALL        1266   /* 字号 - */
#define IDC_LMS_RICH_COLOR        1267   /* 字颜色 */
#define IDC_LMS_RICH_BULLET       1268   /* 项目符号 */

#endif /* RESOURCE_H */
