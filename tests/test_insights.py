import tempfile
import time
import unittest
from contextlib import closing
from pathlib import Path
from unittest.mock import patch

from fastapi.testclient import TestClient
from backend import app as b


class InsightTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        db_path = patch.object(b, 'DB_PATH', Path(folder.name) / 'test.db')
        db_path.start()
        self.addCleanup(db_path.stop)
        b.init_db()
        self.api = TestClient(b.app)
        self.now = int(time.time())
        with closing(b.connect_db()) as db:
            db.execute("INSERT INTO device(device_id,room) VALUES('a','314'),('b','314')")
            db.commit()

    def samples(self, start, end, value, flag='OK', device='a'):
        with closing(b.connect_db()) as db:
            db.executemany('INSERT INTO reading(device_id,ts,temp,humi,aq_index,mq136_aq,mq2_aq,flag) VALUES(?,?,16,42,?,?, -1,?)',
                           [(device, self.now+i, value, value, flag) for i in range(start, end, 5)])
            db.commit()

    def test_trends(self):
        self.samples(-600, -300, 1)
        self.samples(-300, 0, 1.5)
        self.samples(-300, 0, 20, 'SENSOR_ERR')
        self.samples(-300, 0, 50, device='b')
        result = self.api.get('/api/trends?device_id=a')
        self.assertEqual(result.status_code, 200)
        trends = result.json()['metrics']
        self.assertEqual(trends['aq_index']['change_pct'], 50)
        self.assertEqual(len(trends['mq136_aq']['series']), 30)
        self.assertIsNone(trends['mq2_aq']['change_pct'])

    def test_quality_counts_occupied_slots_including_boundary_gaps(self):
        self.samples(-30, 0, 1)
        self.samples(-30, 0, 1)
        self.samples(-30, 0, 2, device='b')
        response = self.api.get('/api/quality?device_id=a&hours=72')
        self.assertEqual(response.status_code, 200)
        data = response.json()
        self.assertEqual(data['occupied'], 6)
        self.assertEqual(data['expected'], 51840)
        self.assertGreater(data['max_gap_seconds'], 259100)
        self.assertEqual(data['metrics']['temp']['avg'], 16)
        self.assertEqual(self.api.get('/api/quality?device_id=a&hours=99').status_code, 422)
        self.assertEqual(self.api.get('/api/quality?device_id=x').status_code, 404)

    def test_event_lifecycle(self):
        url = '/api/ventilation-events'
        event = self.api.post(url, json={'device_id':'a'}).json()
        self.assertEqual(self.api.post(url, json={'device_id':'a'}).status_code, 409)
        path = f"{url}/{event['id']}"
        self.assertEqual(self.api.get(path+'/analysis').json()['status'], 'active')
        self.assertEqual(self.api.post(path+'/finish').status_code, 200)
        self.assertEqual(self.api.post(path+'/finish').status_code, 409)
        self.assertEqual(self.api.get(path+'/analysis').json()['status'], 'pending')
        self.assertEqual(self.api.post(url+'/888/finish').status_code, 404)

    def test_comparison(self):
        self.samples(-1200, -900, 2)
        self.samples(-600, -300, 1, 'CACHED')
        self.samples(-300, 0, 8)
        url = '/api/ventilation-events'
        event = self.api.post(url, json={'device_id':'a', 'started_at':self.now-900, 'ended_at':self.now-600}).json()
        data = self.api.get(f"{url}/{event['id']}/analysis").json()
        self.assertEqual(data.get('status'), 'ready')
        self.assertEqual(data['metrics']['aq_index']['change_pct'], -50)
        self.assertIsNone(data['metrics']['mq2_aq']['change_pct'])
        self.assertEqual(data['metrics']['temp']['delta'], 0)

    def test_sparse_comparison(self):
        self.samples(-910, -900, 1)
        self.samples(-600, -300, 2)
        event = b.create_ventilation_event(b.VentilationEventIn(device_id='a', started_at=self.now-900, ended_at=self.now-600))
        self.assertEqual(b.ventilation_analysis(event['id']).get('status'), 'insufficient')

    def test_dashboard_controls(self):
        html = (Path(__file__).parents[1] / 'web/index.html').read_text(encoding='utf8')
        for item in ['开始通风', '结束通风', '保暖', '/api/quality', '/api/trends', '/api/ventilation-events']:
            self.assertTrue(item in html, item)
        self.assertNotIn('请立即开窗通风', html)
