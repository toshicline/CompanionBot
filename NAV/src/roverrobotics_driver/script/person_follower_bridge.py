#!/usr/bin/env python3
import math
import rclpy
from rclpy.node import Node
from rclpy.action import ActionClient
from action_msgs.msg import GoalStatus, GoalStatusArray
from geometry_msgs.msg import PoseStamped
from nav2_msgs.action import NavigateToPose
from std_msgs.msg import Bool
import tf2_ros
import tf2_geometry_msgs  # noqa: F401 (Required to register PoseStamped with tf2)


class PersonFollowerBridge(Node):
    def __init__(self):
        super().__init__('person_follower_bridge')

        # --- Parameters ---
        self.declare_parameter('person_topic', '/person_pose')
        self.declare_parameter('global_frame', 'map')
        self.declare_parameter('robot_frame', 'base_link')
        self.declare_parameter(
            'follow_bt_xml',
            '/opt/ros/humble/share/nav2_bt_navigator/behavior_trees/follow_point.xml',
        )
        self.declare_parameter('update_rate_hz', 5.0)
        self.declare_parameter('target_timeout_sec', 2.0)

        person_topic = self.get_parameter('person_topic').value
        self.global_frame = self.get_parameter('global_frame').value
        self.robot_frame = self.get_parameter('robot_frame').value
        self.follow_bt_xml = self.get_parameter('follow_bt_xml').value
        update_rate = self.get_parameter('update_rate_hz').value
        self.target_timeout = self.get_parameter('target_timeout_sec').value

        # --- TF2 Setup ---
        self.tf_buffer = tf2_ros.Buffer()
        self.tf_listener = tf2_ros.TransformListener(self.tf_buffer, self)

        # --- Nav2 Action & Topic Interfaces ---
        self.nav_client = ActionClient(self, NavigateToPose, 'navigate_to_pose')
        self.goal_update_pub = self.create_publisher(PoseStamped, '/goal_update', 10)

        # Subscribe to person detections
        self.person_sub = self.create_subscription(
            PoseStamped, person_topic, self.person_callback, 10
        )

        # Monitor Nav2 action statuses to detect when Simple Commander finishes a goal
        self.status_sub = self.create_subscription(
            GoalStatusArray, '/navigate_to_pose/_action/status', self.status_callback, 10
        )

        # Optional manual override topic (publish False to pause, True to resume)
        self.enable_sub = self.create_subscription(
            Bool, '/enable_following', self.enable_callback, 10
        )

        # --- State Variables ---
        self.following_enabled = True
        self.following_active = False
        self.paused_for_external_goal = False
        self.active_goal_uuid = None
        self.latest_target_pose = None
        self.last_detection_time = None

        # Control loop timer
        self.timer = self.create_timer(1.0 / update_rate, self.control_loop)
        self.get_logger().info(
            f'PersonFollowerBridge ready. Listening on {person_topic}, planning in {self.global_frame}.'
        )

    def enable_callback(self, msg: Bool):
        self.following_enabled = msg.data
        if not self.following_enabled and self.following_active:
            self.get_logger().info('Following disabled via topic.')
            self.following_active = False

    def person_callback(self, msg: PoseStamped):
        try:
            # Transform incoming pose (e.g., from camera_optical_frame) into map frame
            map_pose = self.tf_buffer.transform(
                msg, self.global_frame, timeout=rclpy.duration.Duration(seconds=0.1)
            )
            map_pose.pose.position.z = 0.0

            # Point goal orientation from robot toward the person for smoother approach
            map_pose.pose.orientation = self.compute_facing_orientation(map_pose)

            self.latest_target_pose = map_pose
            self.last_detection_time = self.get_clock().now()
        except Exception as e:
            self.get_logger().debug(f'Could not transform person pose: {e}')

    def compute_facing_orientation(self, target_pose: PoseStamped):
        """Computes quaternion facing from robot's current map pose toward target."""
        try:
            robot_tf = self.tf_buffer.lookup_transform(
                self.global_frame, self.robot_frame, rclpy.time.Time()
            )
            dx = target_pose.pose.position.x - robot_tf.transform.translation.x
            dy = target_pose.pose.position.y - robot_tf.transform.translation.y
            yaw = math.atan2(dy, dx)

            q = target_pose.pose.orientation
            q.x = 0.0
            q.y = 0.0
            q.z = math.sin(yaw / 2.0)
            q.w = math.cos(yaw / 2.0)
            return q
        except Exception:
            return target_pose.pose.orientation

    def control_loop(self):
        if not self.following_enabled or self.paused_for_external_goal:
            return

        if self.latest_target_pose is None or self.last_detection_time is None:
            return

        # Check if person detection is stale
        age = (self.get_clock().now() - self.last_detection_time).nanoseconds / 1e9
        if age > self.target_timeout:
            return

        # Refresh timestamp to current sim/wall clock
        self.latest_target_pose.header.stamp = self.get_clock().now().to_msg()

        if self.following_active:
            # Stream updated coordinates to follow_point.xml's GoalUpdater node
            self.goal_update_pub.publish(self.latest_target_pose)
        else:
            # Start a new dynamic following action
            self.start_following(self.latest_target_pose)

    def start_following(self, pose: PoseStamped):
        if not self.nav_client.wait_for_server(timeout_sec=0.2):
            return

        goal_msg = NavigateToPose.Goal()
        goal_msg.pose = pose
        goal_msg.behavior_tree = self.follow_bt_xml

        self.following_active = True
        send_future = self.nav_client.send_goal_async(goal_msg)
        send_future.add_done_callback(self.goal_response_callback)

    def goal_response_callback(self, future):
        goal_handle = future.result()
        if not goal_handle.accepted:
            self.get_logger().warn('Follow goal rejected by Nav2.')
            self.following_active = False
            return

        self.active_goal_uuid = list(goal_handle.goal_id.uuid)
        self.get_logger().info('Started following target.')

        result_future = goal_handle.get_result_async()
        result_future.add_done_callback(self.goal_result_callback)

    def goal_result_callback(self, future):
        status = future.result().status
        self.following_active = False
        self.active_goal_uuid = None

        if status == GoalStatus.STATUS_CANCELED:
            # Preempted by nav2_simple_commander or another client
            self.get_logger().info('Follow goal preempted by location goal. Pausing.')
            self.paused_for_external_goal = True
        elif status == GoalStatus.STATUS_ABORTED:
            self.get_logger().warn('Follow goal aborted by Nav2; will retry on next detection.')

    def status_callback(self, msg: GoalStatusArray):
        """Automatically resumes following once an external Simple Commander goal finishes."""
        if not self.paused_for_external_goal or not msg.status_list:
            return

        latest_status = msg.status_list[-1]
        latest_uuid = list(latest_status.goal_info.goal_id.uuid)

        # Ignore our own canceled goal; look for the external goal reaching a terminal state
        if latest_uuid != self.active_goal_uuid and latest_status.status in (
            GoalStatus.STATUS_SUCCEEDED,
            GoalStatus.STATUS_CANCELED,
            GoalStatus.STATUS_ABORTED,
        ):
            self.get_logger().info('Location goal finished. Resuming person following.')
            self.paused_for_external_goal = False


def main(args=None):
    rclpy.init(args=args)
    node = PersonFollowerBridge()
    try:
        rclpy.spin(node)
    except KeyboardInterrupt:
        pass
    finally:
        node.destroy_node()
        rclpy.shutdown()


if __name__ == '__main__':
    main()
